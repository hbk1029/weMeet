#include "audio_playback.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
#include <cmath>
#include <vector>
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

    // 每 SSRC 的 OpusDec 按需创建（recvRemoteAudio 首次收到对应 SSRC 时）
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

    for (auto& kv : m_decoders) {
        if (kv.second) kv.second->deleteLater();
    }
    m_decoders.clear();
}

void AudioPlayback::playbackCallback(void *userdata, Uint8 *stream, int len)
{
    auto* audio = static_cast<AudioPlayback*>(userdata);
    memset(stream, 0, len);

    audio->m_callbackCount++;

    // 预缓冲：统计所有 SSRC 队列的总帧数
    if (!audio->m_isBuffered.load(memory_order_acquire)) {
        int totalFrames = 0;
        {
            QMutexLocker lck(&audio->m_mutex);
            for (auto& kv : audio->m_ssrcBufs)
                totalFrames += kv.second.size();
        }
        if (totalFrames >= MIN_QUEUE_SIZE) {
            audio->m_isBuffered.store(true, memory_order_release);
        } else {
            if (audio->m_callbackCount <= 3 || audio->m_callbackCount % 100 == 0)
                TRACE("AUDIO_PLAY cb #%d prebuf=%d/%d", audio->m_callbackCount, totalFrames, MIN_QUEUE_SIZE);
            audio->feedAecSilence();
            return;
        }
    }

    // 从每个活跃 SSRC 各取一帧，锁仅保护出队
    QVector<AudioFrame> toMix;
    qint64 earliestMs = std::numeric_limits<qint64>::max();
    {
        QMutexLocker lck(&audio->m_mutex);
        for (auto& kv : audio->m_ssrcBufs) {
            if (!kv.second.isEmpty()) {
                AudioFrame f = kv.second.head();
                kv.second.dequeue();
                toMix.append(f);
                if (f.captureMs > 0 && f.captureMs < earliestMs)
                    earliestMs = f.captureMs;
            }
        }
    }

    if (toMix.isEmpty()) {
        audio->feedAecSilence();
        if (audio->m_callbackCount <= 3 || audio->m_callbackCount % 100 == 0)
            TRACE("AUDIO_PLAY cb #%d queue=0", audio->m_callbackCount);
        return;
    }

    // 软件混音：浮点累加所有 SSRC 的 PCM → tanh 软削波
    if (earliestMs < std::numeric_limits<qint64>::max())
        audio->m_currentPlaybackMs.store(earliestMs, memory_order_release);

    const int samples = FRAME_BYTES / sizeof(int16_t);
    vector<double> mixAccum(samples, 0.0);
    for (const auto& frame : toMix) {
        const int16_t* src = reinterpret_cast<const int16_t*>(frame.pcm.constData());
        int srcSamples = frame.pcm.size() / static_cast<int>(sizeof(int16_t));
        for (int i = 0; i < min(samples, srcSamples); i++)
            mixAccum[i] += static_cast<double>(src[i]);
    }
    // tanh 软削波（与录制混音一致）
    vector<int16_t> mixedPcm(samples);
    for (int i = 0; i < samples; i++)
        mixedPcm[i] = static_cast<int16_t>(tanh(mixAccum[i] / 32768.0) * 32767.0);

    int mixLen = samples * static_cast<int>(sizeof(int16_t));
    if (mixLen > len) mixLen = len;
    SDL_MixAudioFormat(stream, reinterpret_cast<Uint8*>(mixedPcm.data()),
                      AUDIO_S16LSB, mixLen, SDL_MIX_MAXVOLUME);
    audio->feedAecPlayback(mixedPcm.data(), mixLen);

    if (audio->m_callbackCount <= 3 || audio->m_callbackCount % 100 == 0)
        TRACE("AUDIO_PLAY cb #%d streams=%d", audio->m_callbackCount, static_cast<int>(toMix.size()));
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
    QMutexLocker lck(&m_mutex);
    m_playbackQueue.clear();
    m_ssrcBufs.clear();
}

OpusDec* AudioPlayback::getOrCreateDecoder(unsigned int ssrc)
{
    auto it = m_decoders.find(ssrc);
    if (it != m_decoders.end()) return it->second;

    OpusDec* dec = new OpusDec(nullptr);
    connect(dec, &OpusDec::sig_decodedData, this,
            [this, ssrc](QByteArray pcm, qint64 captureMs) {
        slot_playAudioFrame(pcm, captureMs, ssrc);
    });
    m_decoders[ssrc] = dec;
    TRACE("AUDIO_DEC create decoder ssrc=%u", ssrc);
    return dec;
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

void AudioPlayback::insertSilence(int gap, qint64 captureMs, unsigned int ssrc)
{
    int lostBeforeFec = gap - 1;
    for (int i = 0; i < lostBeforeFec; i++) {
        QByteArray silence(FRAME_BYTES, 0);
        qint64 lostMs = captureMs - (gap - i) * FRAME_DURATION_MS;
        if (lostMs < 0) lostMs = 0;
        slot_playAudioFrame(silence, lostMs, ssrc);
        m_silenceInserted++;
    }
    TRACE("AUDIO_FEC gap=%d lost=%d silence=%d", gap, lostBeforeFec, m_silenceInserted);
}

void AudioPlayback::feedAecSilence()
{
    if (m_pAudioDsp) {
        int16_t silence[960] = {};
        m_pAudioDsp->pushPlayback(silence);
    }
}

void AudioPlayback::feedAecPlayback(const int16_t* pcm, int bytes)
{
    if (m_pAudioDsp)
        m_pAudioDsp->pushPlayback(pcm);
    Q_UNUSED(bytes);
}

void AudioPlayback::recvRemoteAudio(QByteArray data, qint64 captureMs, unsigned int ssrc, unsigned short seq)
{
    if (data.isEmpty()) return;

    int gap = checkLoss(ssrc, seq);
    OpusDec* dec = getOrCreateDecoder(ssrc);

    if (gap > 1)
        insertSilence(gap, captureMs, ssrc);

    if (gap == 1) {
        qint64 lostMs = std::max(captureMs - FRAME_DURATION_MS, 0LL);
        dec->slot_decodeFec(data, lostMs);
        m_fecRecovered++;
        if (m_fecRecovered <= 5 || m_fecRecovered % 50 == 0)
            TRACE("AUDIO_FEC recovered #%d ssrc=%u capMs=%lld", m_fecRecovered, ssrc, lostMs);
    }

    dec->slot_decode(data, captureMs);
}

void AudioPlayback::slot_playAudioFrame(QByteArray pcm, qint64 captureMs, unsigned int ssrc)
{
    if (!m_running) return;
    QMutexLocker lck(&m_mutex);
    // 路由到对应 SSRC 的独立缓冲
    auto& buf = m_ssrcBufs[ssrc];
    while (buf.size() >= SSRC_BUF_MAX_FRAMES)
        buf.dequeue();
    AudioFrame frame;
    frame.pcm       = pcm;
    frame.captureMs = captureMs;
    frame.ssrc      = ssrc;
    buf.enqueue(frame);
    if (captureMs > 0)
        m_latestEnqueuedMs.store(captureMs, memory_order_release);
    m_enqCount++;
    if (m_enqCount <= 5 || m_enqCount % 100 == 0)
        TRACE("AUDIO_ENQ #%d ssrc=%u capMs=%lld buf=%d",
              m_enqCount, ssrc, captureMs, static_cast<int>(buf.size()));

    Q_EMIT sig_remotePcmForMix(pcm, ssrc, captureMs);
}
