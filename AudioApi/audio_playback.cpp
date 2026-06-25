#include "audio_playback.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
using namespace std;

AudioPlayback::AudioPlayback(QObject *parent)
    : QObject(parent)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        qDebug() << "[AudioPlayback] SDL audio init failed:" << SDL_GetError();
        return;
    }

    SDL_AudioSpec desired;
    SDL_AudioSpec obtained;
    SDL_zero(desired);
    desired.freq     = 48000;
    desired.format   = AUDIO_S16LSB;
    desired.channels = 1;
    desired.samples  = 960;
    desired.callback = playbackCallback;
    desired.userdata = this;

    m_deviceId = SDL_OpenAudioDevice(NULL, 0, &desired, &obtained, 0);
    if (m_deviceId == 0) {
        qDebug() << "[AudioPlayback] open device failed:" << SDL_GetError();
        return;
    }
    qDebug() << "[AudioPlayback] device opened:" << obtained.freq
             << "ch=" << static_cast<int>(obtained.channels)
             << "samples=" << obtained.samples;
    if (obtained.samples != 960 || obtained.freq != 48000
        || obtained.channels != 1 || obtained.format != AUDIO_S16LSB) {
        qWarning() << "[AudioPlayback] params mismatch: expected 48000/S16/1/960"
                   << "got" << obtained.freq << "/" << obtained.format
                   << "/" << static_cast<int>(obtained.channels) << "/" << obtained.samples;
    }

    // Opus 解码器：nullptr 父对象，析构时 deleteLater 安全释放
    m_pOpus = new OpusDec(nullptr);
    connect(m_pOpus, &OpusDec::sig_decodedData, this,
            &AudioPlayback::slot_playAudioFrame);
}

AudioPlayback::~AudioPlayback()
{
    if (m_running) {
        SDL_PauseAudioDevice(m_deviceId, 1);
    }
    if (m_deviceId != 0) {
        SDL_CloseAudioDevice(m_deviceId);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);

    if (m_pOpus) {
        m_pOpus->deleteLater();
        m_pOpus = nullptr;
    }
}

void AudioPlayback::playbackCallback(void *userdata, Uint8 *stream, int len)
{
    auto* audio = static_cast<AudioPlayback*>(userdata);
    memset(stream, 0, len);

    audio->m_callbackCount++;

    // 预缓冲阶段：不播放，用静音填充
    if (!audio->m_isBuffered.load(memory_order_acquire)) {
        int qsz;
        {
            lock_guard<mutex> lck(audio->m_mutex);
            qsz = static_cast<int>(audio->m_playbackQueue.size());
        }
        if (qsz >= MIN_QUEUE_SIZE) {
            audio->m_isBuffered.store(true, memory_order_release);
        } else {
            if (audio->m_callbackCount <= 3 || audio->m_callbackCount % 100 == 0)
                TRACE("AUDIO_PLAY cb #%d prebuf=%d/%d", audio->m_callbackCount, qsz, MIN_QUEUE_SIZE);
            audio->feedAecSilence();
            return;
        }
    }

    // 锁仅保护队列出队，音频混合和 AEC 喂递在锁外执行
    AudioFrame frame;
    bool hasFrame = false;
    {
        lock_guard<mutex> lck(audio->m_mutex);
        if (!audio->m_playbackQueue.empty()) {
            frame = audio->m_playbackQueue.front();
            audio->m_playbackQueue.pop_front();
            hasFrame = true;
        }
    }

    if (hasFrame) {
        if (frame.captureMs > 0)
            audio->m_currentPlaybackMs.store(frame.captureMs, memory_order_release);
        int mixLen = frame.pcm.size();
        if (mixLen > len) mixLen = len;
        SDL_MixAudioFormat(stream, (Uint8*)frame.pcm.data(), AUDIO_S16LSB,
                          mixLen, SDL_MIX_MAXVOLUME);
        audio->feedAecPlayback(reinterpret_cast<const int16_t*>(frame.pcm.constData()),
                                frame.pcm.size());
    } else {
        audio->feedAecSilence();
    }

    if (audio->m_callbackCount <= 3 || audio->m_callbackCount % 100 == 0)
        TRACE("AUDIO_PLAY cb #%d queue=%d", audio->m_callbackCount, hasFrame);
}

void AudioPlayback::start()
{
    if (m_running) return;
    SDL_PauseAudioDevice(m_deviceId, 0);
    m_running = true;
}

void AudioPlayback::stop()
{
    if (!m_running) return;
    SDL_PauseAudioDevice(m_deviceId, 1);
    m_running = false;
    m_isBuffered.store(false, memory_order_release);
    lock_guard<mutex> lck(m_mutex);
    m_playbackQueue.clear();
}

int AudioPlayback::checkLoss(unsigned int ssrc, unsigned short seq)
{
    if (seq == 0) return 0;
    auto it = m_lastSeq.find(ssrc);
    if (it == m_lastSeq.end()) {
        m_lastSeq[ssrc] = seq;
        return 0;
    }
    unsigned short expected = it->second + 1;
    int gap = (seq - expected) & 0xFFFF;
    if (gap > SEQ_WRAP) gap = 0;
    m_lastSeq[ssrc] = seq;
    return gap;
}

void AudioPlayback::insertSilence(int gap, qint64 captureMs)
{
    int lostBeforeFec = gap - 1;
    for (int i = 0; i < lostBeforeFec; i++) {
        QByteArray silence(FRAME_BYTES, 0);
        qint64 lostMs = captureMs - (gap - i) * FRAME_DURATION_MS;
        if (lostMs < 0) lostMs = 0;
        slot_playAudioFrame(silence, lostMs);
        m_silenceInserted++;
    }
    TRACE("AUDIO_FEC gap=%d lost=%d silence=%d", gap, lostBeforeFec, m_silenceInserted);
}

void AudioPlayback::feedAecSilence()
{
    if (m_pDSP && m_pDSP->isInit())
        m_pDSP->slot_addSilence();
}

void AudioPlayback::feedAecPlayback(const int16_t* pcm, int bytes)
{
    if (m_pDSP && m_pDSP->isInit())
        m_pDSP->slot_addPlayback(reinterpret_cast<const spx_int16_t*>(pcm));
    Q_UNUSED(bytes);
}

void AudioPlayback::recvRemoteAudio(QByteArray data, qint64 captureMs, unsigned int ssrc, unsigned short seq)
{
    if (data.isEmpty()) return;

    int gap = checkLoss(ssrc, seq);

    if (gap > 1) {
        insertSilence(gap, captureMs);
    }

    if (gap == 1) {
        qint64 lostMs = captureMs - FRAME_DURATION_MS;
        if (lostMs < 0) lostMs = 0;
        m_pendingSsrc = ssrc;
        if (m_pOpus) {
            m_pOpus->slot_decodeFec(data, lostMs);
        }
        m_fecRecovered++;
        if (m_fecRecovered <= 5 || m_fecRecovered % 50 == 0)
            TRACE("AUDIO_FEC recovered #%d ssrc=%u capMs=%lld", m_fecRecovered, ssrc, lostMs);
    }

    m_rxCount++;
    if (m_rxCount <= 3 || m_rxCount % 100 == 0) {
        int qsz;
        { lock_guard<mutex> lck(m_mutex); qsz = static_cast<int>(m_playbackQueue.size()); }
        TRACE("AUDIO_RX #%d len=%d queue=%d capMs=%lld ssrc=%u seq=%u gap=%d",
              m_rxCount, data.size(), qsz, captureMs, ssrc, seq, gap);
    }
    m_pendingSsrc = ssrc;
    if (m_pOpus) {
        m_pOpus->slot_decode(data, captureMs);
    }
}

void AudioPlayback::slot_playAudioFrame(QByteArray pcm, qint64 captureMs)
{
    if (!m_running) return;
    lock_guard<mutex> lck(m_mutex);
    while (m_playbackQueue.size() >= MAX_QUEUE_SIZE) {
        m_playbackQueue.pop_front();
    }
    AudioFrame frame;
    frame.pcm       = pcm;
    frame.captureMs = captureMs;
    m_playbackQueue.push_back(frame);
    if (captureMs > 0)
        m_latestEnqueuedMs.store(captureMs, memory_order_release);
    m_enqCount++;
    if (m_enqCount <= 5 || m_enqCount % 100 == 0)
        TRACE("AUDIO_ENQ #%d queue=%d capMs=%lld ssrc=%u",
              m_enqCount, static_cast<int>(m_playbackQueue.size()), captureMs, m_pendingSsrc);

    Q_EMIT sig_remotePcmForMix(pcm, m_pendingSsrc, captureMs);
}
