#include "audio_playback.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
using namespace std;

#ifdef USE_SDL2

AudioPlayback::AudioPlayback(QObject *parent)
    : QObject(parent)
    , m_speakerId(0)
    , m_running(false)
    , m_isBuffered(false)
    , m_pOpusDecoder(nullptr)
{
    // SDL_InitSubSystem 引用计数，Read/Write 各自独立管理持有引用
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        qDebug() << "AudioPlayback: Failed to initialize SDL audio:" << SDL_GetError();
        return;
    }

    SDL_AudioSpec wantedSpec;
    SDL_AudioSpec obtainedSpec;
    SDL_zero(wantedSpec);
    wantedSpec.freq = 48000;
    wantedSpec.format = AUDIO_S16LSB;
    wantedSpec.channels = 1;
    wantedSpec.samples = 960;
    wantedSpec.callback = playbackCallback;
    wantedSpec.userdata = this;

    m_speakerId = SDL_OpenAudioDevice(NULL, 0, &wantedSpec, &obtainedSpec, 0);
    if (m_speakerId == 0) {
        qDebug() << "AudioPlayback: Failed to open audio device:" << SDL_GetError();
        return;
    }
    qDebug() << "[AUDIO_OUT] 设备已打开: freq=" << obtainedSpec.freq
             << "channels=" << static_cast<int>(obtainedSpec.channels)
             << "samples=" << obtainedSpec.samples
             << "format=" << obtainedSpec.format;
    if (obtainedSpec.samples != 960 || obtainedSpec.freq != 48000
        || obtainedSpec.channels != 1 || obtainedSpec.format != AUDIO_S16LSB) {
        qWarning() << "[AUDIO_OUT] SDL 协商参数与预期不符: expected 48000/S16/1/960"
                   << "got" << obtainedSpec.freq << "/" << obtainedSpec.format
                   << "/" << static_cast<int>(obtainedSpec.channels) << "/" << obtainedSpec.samples;
    }

    // 创建 Opus 解码器，解码后 PCM 直接入队播放
    m_pOpusDecoder = new OpusDec(this);
    connect(m_pOpusDecoder, &OpusDec::sig_decodedData, this,
            &AudioPlayback::slot_playAudioFrame);  // sig_decodedData(QByteArray, qint64) → slot_playAudioFrame(QByteArray, qint64)
}

AudioPlayback::~AudioPlayback()
{
    if (m_running) {
        SDL_PauseAudioDevice(m_speakerId, 1);
    }
    if (m_speakerId != 0) {
        SDL_CloseAudioDevice(m_speakerId);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    // m_pOpusDecoder 由 Qt 父子关系自动释放(parent=this)
}

void AudioPlayback::playbackCallback(void *userdata, Uint8 *stream, int len)
{
    auto* audio = static_cast<AudioPlayback*>(userdata);
    memset(stream, 0, len);

    audio->m_playCbCount++;
    int qsz = 0;
    {
        lock_guard<mutex> lck(audio->m_mutex);
        qsz = static_cast<int>(audio->m_playbackQueue.size());

        // 预缓冲阶段：缓冲不足时不播放，用静音填充避免爆破音
        if (!audio->m_isBuffered) {
            if (qsz >= kPreBufTarget) {
                audio->m_isBuffered = true;
            } else {
                if (audio->m_playCbCount <= 3 || audio->m_playCbCount % 100 == 0)
                    TRACE("AUDIO_PLAY cb #%d prebuf=%d/%d", audio->m_playCbCount, qsz, kPreBufTarget);
                audio->feedAecSilence();
                return;
            }
        }

        if (!audio->m_playbackQueue.empty()) {
            AudioFrame frame = audio->m_playbackQueue.front();
            audio->m_playbackQueue.pop_front();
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
    }
    if (audio->m_playCbCount <= 3 || audio->m_playCbCount % 100 == 0)
        TRACE("AUDIO_PLAY cb #%d queue=%d", audio->m_playCbCount, qsz);
}

void AudioPlayback::start()
{
    if (m_running) return;
    SDL_PauseAudioDevice(m_speakerId, 0);
    m_running = true;
}

void AudioPlayback::stop()
{
    if (!m_running) return;
    SDL_PauseAudioDevice(m_speakerId, 1);
    m_running = false;
    // 重置预缓冲状态，下次打开时重新缓冲
    m_isBuffered = false;
    { lock_guard<mutex> lck(m_mutex); m_playbackQueue.clear(); }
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
    if (gap > kSeqWrapThreshold) gap = 0;
    m_lastSeq[ssrc] = seq;
    return gap;
}

void AudioPlayback::insertSilence(int gap, qint64 captureMs)
{
    int lostBeforeFec = gap - 1;
    for (int i = 0; i < lostBeforeFec; i++) {
        QByteArray silence(kFrameSizeBytes, 0);
        qint64 lostMs = captureMs - (gap - i) * kFrameDurationMs;
        if (lostMs < 0) lostMs = 0;
        slot_playAudioFrame(silence, lostMs);
        m_silenceInserted++;
    }
    TRACE("AUDIO_FEC gap=%d lost=%d silence=%d", gap, lostBeforeFec, m_silenceInserted);
}

void AudioPlayback::feedAecSilence()
{
    if (m_pDSP && m_pDSP->isInit())
        m_pDSP->enqueuePlaybackSilence();
}

void AudioPlayback::feedAecPlayback(const int16_t* pcm, int bytes)
{
    if (m_pDSP && m_pDSP->isInit())
        m_pDSP->queuePlayback(reinterpret_cast<const spx_int16_t*>(pcm));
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
        qint64 lostMs = captureMs - kFrameDurationMs;
        if (lostMs < 0) lostMs = 0;
        m_pendingSsrc = ssrc;
        if (m_pOpusDecoder) {
            m_pOpusDecoder->slot_decodeFec(data, lostMs);
        }
        m_fecRecovered++;
        if (m_fecRecovered <= 5 || m_fecRecovered % 50 == 0)
            TRACE("AUDIO_FEC recovered #%d ssrc=%u capMs=%lld", m_fecRecovered, ssrc, lostMs);
    }

    // ── 正常解码当前帧 ──
    m_rxCount++;
    if (m_rxCount <= 3 || m_rxCount % 100 == 0) {
        int qsz;
        { lock_guard<mutex> lck(m_mutex); qsz = static_cast<int>(m_playbackQueue.size()); }
        TRACE("AUDIO_RX #%d len=%d queue=%d capMs=%lld ssrc=%u seq=%u gap=%d thread=%lu",
              m_rxCount, data.size(), qsz, captureMs, ssrc, seq, gap, GetCurrentThreadId());
    }
    m_pendingSsrc = ssrc;
    if (m_pOpusDecoder) {
        m_pOpusDecoder->slot_decode(data, captureMs);
    }
}

void AudioPlayback::slot_playAudioFrame(QByteArray recvBuffer, qint64 captureMs)
{
    if (!m_running) return;
    lock_guard<mutex> lck(m_mutex);
    // 队列无上限会导致延迟持续累积，超过阈值丢弃最旧帧
    while (m_playbackQueue.size() >= kMaxQueueSize) {
        m_playbackQueue.pop_front();
    }
    AudioFrame frame;
    frame.pcm = recvBuffer;
    frame.captureMs = captureMs;
    m_playbackQueue.push_back(frame);
    if (captureMs > 0)
        m_latestEnqueuedMs.store(captureMs, memory_order_release);
    m_enqCount++;
    if (m_enqCount <= 5 || m_enqCount % 100 == 0)
        TRACE("AUDIO_ENQ #%d queue=%d capMs=%lld ssrc=%u isOpen=%d",
              m_enqCount, static_cast<int>(m_playbackQueue.size()), captureMs, m_pendingSsrc, (m_running ? 1 : 0));
    // 通知 MeetingDialog：远端解码 PCM + SSRC → 录制多路混音
    Q_EMIT sig_remotePcmForMix(recvBuffer, m_pendingSsrc, captureMs);
}

#endif // USE_SDL2
