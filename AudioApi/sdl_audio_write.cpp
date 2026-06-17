#include "sdl_audio_write.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
using namespace std;

#ifdef USE_SDL2

SDLAudioWrite::SDLAudioWrite(QObject *parent)
    : QObject(parent)
    , m_dev(0)
    , m_isOpen(false)
    , m_isBuffered(false)
    , m_pOpusDecoder(nullptr)
{
    // SDL_InitSubSystem 引用计数，Read/Write 各自独立管理持有引用
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        qDebug() << "SDLAudioWrite: Failed to initialize SDL audio:" << SDL_GetError();
        return;
    }

    SDL_AudioSpec wantedSpec;
    SDL_AudioSpec obtainedSpec;
    SDL_zero(wantedSpec);
    wantedSpec.freq = 48000;
    wantedSpec.format = AUDIO_S16LSB;
    wantedSpec.channels = 1;
    wantedSpec.samples = 960;
    wantedSpec.callback = audioCallback;
    wantedSpec.userdata = this;

    m_dev = SDL_OpenAudioDevice(NULL, 0, &wantedSpec, &obtainedSpec, 0);
    if (m_dev == 0) {
        qDebug() << "SDLAudioWrite: Failed to open audio device:" << SDL_GetError();
        return;
    }
    qDebug() << "[AUDIO_OUT] 设备已打开: freq=" << obtainedSpec.freq
             << "channels=" << (int)obtainedSpec.channels
             << "samples=" << obtainedSpec.samples
             << "format=" << obtainedSpec.format;
    if (obtainedSpec.samples != 960 || obtainedSpec.freq != 48000
        || obtainedSpec.channels != 1 || obtainedSpec.format != AUDIO_S16LSB) {
        qWarning() << "[AUDIO_OUT] SDL 协商参数与预期不符: expected 48000/S16/1/960"
                   << "got" << obtainedSpec.freq << "/" << obtainedSpec.format
                   << "/" << (int)obtainedSpec.channels << "/" << obtainedSpec.samples;
    }

    // 创建 Opus 解码器，解码后 PCM 直接入队播放
    m_pOpusDecoder = new OpusDecoder(this);
    connect(m_pOpusDecoder, &OpusDecoder::sig_decodedData, this,
            &SDLAudioWrite::slot_playAudioFrame);  // sig_decodedData(QByteArray, qint64) → slot_playAudioFrame(QByteArray, qint64)
}

SDLAudioWrite::~SDLAudioWrite()
{
    if (m_isOpen) {
        SDL_PauseAudioDevice(m_dev, 1);
    }
    if (m_dev != 0) {
        SDL_CloseAudioDevice(m_dev);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    // m_pOpusDecoder 由 Qt 父子关系自动释放(parent=this)
}

void SDLAudioWrite::audioCallback(void *userdata, Uint8 *stream, int len)
{
    SDLAudioWrite *audio = (SDLAudioWrite *)userdata;
    memset(stream, 0, len);

    audio->m_playCbCount++;
    int qsz = 0;
    {
        lock_guard<mutex> lck(audio->m_mutex);
        qsz = (int)audio->m_audioQueue.size();

        // 预缓冲阶段：缓冲不足时不播放，用静音填充避免爆破音
        if (!audio->m_isBuffered) {
            if (qsz >= kPreBufTarget) {
                audio->m_isBuffered = true;
            } else {
                if (audio->m_playCbCount <= 3 || audio->m_playCbCount % 100 == 0)
                    TRACE("AUDIO_PLAY cb #%d prebuf=%d/%d", audio->m_playCbCount, qsz, kPreBufTarget);
                // 预缓冲期也喂静音给 AEC 环形缓冲，避免单麦场景下采集端 AEC 缺参考帧
                if (audio->m_pDSP && audio->m_pDSP->isInit()) {
                    audio->m_pDSP->enqueuePlaybackSilence();
                }
                return;  // 静音，等待缓冲
            }
        }

        if (!audio->m_audioQueue.empty()) {
            AudioFrame frame = audio->m_audioQueue.front();
            audio->m_audioQueue.pop_front();
            // 音视频同步：更新当前播放帧的采集时间戳
            if (frame.captureMs > 0)
                audio->m_currentPlaybackMs.store(frame.captureMs, memory_order_release);
            int mixLen = frame.pcm.size();
            if (mixLen > len) mixLen = len;
            SDL_MixAudioFormat(stream, (Uint8*)frame.pcm.data(), AUDIO_S16LSB,
                              mixLen, SDL_MIX_MAXVOLUME);
            // 远端 PCM 入队 AEC 环形缓冲（采集线程消费时自动对齐时序）
            if (audio->m_pDSP && audio->m_pDSP->isInit()) {
                audio->m_pDSP->queuePlayback(reinterpret_cast<const spx_int16_t*>(frame.pcm.constData()));
            }
        } else {
            // 队列为空时喂静音帧给 AEC，避免单麦场景下 AEC 缺参考帧
            if (audio->m_pDSP && audio->m_pDSP->isInit()) {
                audio->m_pDSP->enqueuePlaybackSilence();
            }
        }
    }
    if (audio->m_playCbCount <= 3 || audio->m_playCbCount % 100 == 0)
        TRACE("AUDIO_PLAY cb #%d queue=%d", audio->m_playCbCount, qsz);
}

void SDLAudioWrite::startAudio()
{
    if (m_isOpen) return;
    SDL_PauseAudioDevice(m_dev, 0);
    m_isOpen = true;
}

void SDLAudioWrite::stopAudio()
{
    if (!m_isOpen) return;
    SDL_PauseAudioDevice(m_dev, 1);
    m_isOpen = false;
    // 重置预缓冲状态，下次打开时重新缓冲
    m_isBuffered = false;
    { lock_guard<mutex> lck(m_mutex); m_audioQueue.clear(); }
}

void SDLAudioWrite::recvRemoteAudio(QByteArray data, qint64 captureMs, unsigned int ssrc, unsigned short seq)
{
    if (data.isEmpty()) return;

    // ── 丢包检测：RTP 序列号跳变 ──────────────────────────
    // seq 为 0 表示 TCP 降级路径或发送端未传 seq，跳过检测直接解码
    int gap = 0;
    if (seq > 0) {
        auto it = m_lastSeq.find(ssrc);
        if (it != m_lastSeq.end()) {
            // 16 位序列号自动处理回绕：(seq - expected) & 0xFFFF
            unsigned short expected = it->second + 1;
            gap = (seq - expected) & 0xFFFF;
            // 首次收到（gap 可能极大但非丢包）：gap > 32768 视为回绕/重连
            if (gap > 32768) gap = 0;
        }
        m_lastSeq[ssrc] = seq;
    }

    // ── 多包连续丢失：FEC 只能恢复紧邻上一帧，更早的丢包填静音 ──
    if (gap > 1) {
        int lostBeforeFec = gap - 1;  // FEC 恢复最后一帧，其余填静音
        for (int i = 0; i < lostBeforeFec; i++) {
            QByteArray silence(1920, 0);
            // 估算丢失帧的采集时间戳：当前 captureMs 倒推 (gap - i) * 20ms
            qint64 lostMs = captureMs - (gap - i) * 20;
            if (lostMs < 0) lostMs = 0;
            m_pendingSsrc = ssrc;
            slot_playAudioFrame(silence, lostMs);
            m_silenceInserted++;
        }
        TRACE("AUDIO_FEC gap=%d lost=%d silence=%d ssrc=%u",
              gap, lostBeforeFec, m_silenceInserted, ssrc);
    }

    // ── 单包丢失：FEC 从当前包恢复丢失帧 ──
    if (gap == 1) {
        qint64 lostMs = captureMs - 20;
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
        { lock_guard<mutex> lck(m_mutex); qsz = (int)m_audioQueue.size(); }
        TRACE("AUDIO_RX #%d len=%d queue=%d capMs=%lld ssrc=%u seq=%u gap=%d thread=%lu",
              m_rxCount, data.size(), qsz, captureMs, ssrc, seq, gap, GetCurrentThreadId());
    }
    m_pendingSsrc = ssrc;
    if (m_pOpusDecoder) {
        m_pOpusDecoder->slot_decode(data, captureMs);
    }
}

void SDLAudioWrite::slot_playAudioFrame(QByteArray recvBuffer, qint64 captureMs)
{
    if (!m_isOpen) return;
    lock_guard<mutex> lck(m_mutex);
    // 队列无上限会导致延迟持续累积，超过阈值丢弃最旧帧
    while ((int)m_audioQueue.size() >= kMaxQueueSize) {
        m_audioQueue.pop_front();
    }
    AudioFrame frame;
    frame.pcm = recvBuffer;
    frame.captureMs = captureMs;
    m_audioQueue.push_back(frame);
    m_enqCount++;
    if (m_enqCount <= 5 || m_enqCount % 100 == 0)
        TRACE("AUDIO_ENQ #%d queue=%d capMs=%lld ssrc=%u isOpen=%d",
              m_enqCount, (int)m_audioQueue.size(), captureMs, m_pendingSsrc, (int)m_isOpen);
    // 通知 MeetingDialog：远端解码 PCM + SSRC → 录制多路混音
    Q_EMIT sig_remotePcmForMix(recvBuffer, m_pendingSsrc);
}

#endif // USE_SDL2
