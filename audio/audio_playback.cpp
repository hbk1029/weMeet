#include "audio_playback.h"
#include "audio_dsp.h"
#include "audio_decoder.h"
#include "tracelog.h"
#include <cstring>
#ifdef FEATURE_RTC_QOS_TELEMETRY
#include "../telemetry/rtc_qos_collector.h"
#endif
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
#include "../stats_collector.h"
#endif

extern "C" {
#include <SDL.h>
}

// 构造函数：通过初始化列表初始化所有成员变量
AudioPlayback::AudioPlayback(QObject *parent)
    : QObject(parent),
      m_device(0),
      m_running(false),
      m_isBuffer(false),
      m_pAudioDsp(nullptr),
      m_currentPlaybackMs(0)
{
#ifdef FEATURE_TEST_AUTOMATION
    m_syntheticPlaybackTimer.setTimerType(Qt::PreciseTimer);
    m_syntheticPlaybackTimer.setInterval(20);
    connect(&m_syntheticPlaybackTimer, &QTimer::timeout,
            this, &AudioPlayback::syntheticPlaybackTick);
#endif
}

// 析构函数：销毁播放设备
AudioPlayback::~AudioPlayback()
{
    destroy();
}

// 初始化音频播放设备
bool AudioPlayback::init()
{
    // 防止重复初始化
    if (m_device != 0) {
        TRACE("AUDIO_PLAY init: already initialized");
        return false;
    }
    // 初始化 SDL 音频子系统
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        TRACE("AUDIO_PLAY SDL_InitSubSystem FAIL: %s", SDL_GetError());
        return false;
    }

    // 设置期望的音频参数并打开设备
    SDL_AudioSpec desired;
    SDL_AudioSpec obtained;
    SDL_zero(desired);
    desired.freq     = SAMPLE_RATE;
    desired.format   = AUDIO_S16LSB;
    desired.channels = CHANNELS;
    desired.samples  = SAMPLES;
    desired.callback = playbackCallback;
    desired.userdata = this;

    m_device = SDL_OpenAudioDevice(nullptr, 0, &desired, &obtained, 0);
    if (m_device == 0) {
        TRACE("AUDIO_PLAY SDL_OpenAudioDevice FAIL: %s", SDL_GetError());
        return false;
    }
    TRACE("AUDIO_PLAY init OK: dev=%u freq=%d ch=%d samples=%d",
          m_device, obtained.freq, obtained.channels, obtained.samples);

    // 启动播放
    start();
    return true;
}

#ifdef FEATURE_TEST_AUTOMATION
bool AudioPlayback::initSynthetic()
{
    if (m_running) return false;
    m_isBuffer.store(false);
    m_running = true;
    m_syntheticPlaybackTimer.start();
    return true;
}
#endif

// 销毁音频播放设备
void AudioPlayback::destroy()
{
    // 停止播放
    stop();

    // 清理 per-SSRC 解码器
    for (auto& kv : m_remoteStreams) {
        if (kv.decoder) {
            kv.decoder->destroy();
            kv.decoder->deleteLater();
        }
    }
    m_remoteStreams.clear();

    // 关闭设备
    if (m_device != 0) {
        SDL_CloseAudioDevice(m_device);
        m_device = 0;
    }

    // 退出音频子系统
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

// 启动播放
void AudioPlayback::start()
{
    if (m_running) return;
    SDL_PauseAudioDevice(m_device, 0);
    m_running = true;
}

// 停止播放并清空队列
void AudioPlayback::stop()
{
    if (!m_running) return;
#ifdef FEATURE_TEST_AUTOMATION
    m_syntheticPlaybackTimer.stop();
#endif
    if (m_device != 0) SDL_PauseAudioDevice(m_device, 1);
    m_running = false;
    m_isBuffer.store(false);
    QMutexLocker lock(&m_mutex);
    m_queue.clear();
    m_playedMs.clear();
    m_currentPlaybackMs.store(0, std::memory_order_release);
}

#ifdef FEATURE_TEST_AUTOMATION
void AudioPlayback::syntheticPlaybackTick()
{
    if (!m_running) return;
    if (!m_isBuffer.load()) {
        QMutexLocker lock(&m_mutex);
        if (m_queue.size() < QUEUE_MIN) return;
        m_isBuffer.store(true);
    }

    AudioFrame frame;
    int remainingFrames = 0;
    {
        QMutexLocker lock(&m_mutex);
        if (!m_queue.isEmpty()) {
            frame = m_queue.dequeue();
            if (!frame.pcm.isEmpty())
                m_playedMs[frame.ssrc] = {frame.captureMs, std::chrono::steady_clock::now()};
        }
        remainingFrames = m_queue.size();
    }
    if (frame.pcm.isEmpty()) {
        // An underrun ends the buffered state. Requiring QUEUE_MIN frames on
        // recovery prevents the post-mute path from running with a different
        // playout delay than the initial path.
        m_isBuffer.store(false);
        return;
    }
    m_currentPlaybackMs.store(frame.captureMs, std::memory_order_release);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    if (StatsCollector::isEnabled())
        StatsCollector::instance()->recordPresentedAudioFrame(
            frame.pcm, frame.captureMs, frame.ssrc);
#endif
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordFrameRendered(frame.ssrc);
    RtcQosCollector::instance()->setAudioFifoMs(frame.ssrc, remainingFrames * 20);
#endif
}
#endif

// 设置音频 DSP 处理器（用于 AEC 回声消除）
void AudioPlayback::setAudioDsp(AudioDsp *dsp)
{
    m_pAudioDsp = dsp;
}

// 将 PCM 音频帧放入播放队列
void AudioPlayback::pushFrame(QByteArray pcm, qint64 captureMs, unsigned int ssrc)
{
    if (!m_running) return;

    QMutexLocker lock(&m_mutex);

    // 队列已满时丢弃最旧的帧，避免内存无限增长
    while (m_queue.size() >= QUEUE_MAX) {
        const AudioFrame dropped = m_queue.dequeue();
#ifdef FEATURE_RTC_QOS_TELEMETRY
        RtcQosCollector::instance()->recordAudioFifoDrop(dropped.ssrc);
#endif
    }

    // 构造帧并入队
    AudioFrame frame;
    frame.pcm       = pcm;
    frame.captureMs = captureMs;
    frame.ssrc      = ssrc;
    m_queue.enqueue(frame);
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->setAudioFifoMs(ssrc, m_queue.size() * 20);
#endif
}

// SDL 音频回调函数：由 SDL 音频线程调用，填充播放缓冲区
void AudioPlayback::playbackCallback(void *userdata, Uint8 *stream, int len)
{
    auto *self = reinterpret_cast<AudioPlayback *>(userdata);

    // 清空输出缓冲区
    memset(stream, 0, len);

    // 预缓冲：队列积累到 QUEUE_MIN 帧后才开始播放，防止卡顿
    if (!self->m_isBuffer.load()) {
        QMutexLocker lock(&self->m_mutex);
        if (self->m_queue.size() >= QUEUE_MIN) {
            self->m_isBuffer.store(true);
        } else {
            // 缓冲不足，输出静音
            return;
        }
    }

    // 从队列中取出一帧
    AudioFrame frame;
#ifdef FEATURE_RTC_QOS_TELEMETRY
    int remainingFrames = 0;
#endif
    {
        QMutexLocker lock(&self->m_mutex);
        if (!self->m_queue.isEmpty()) {
            frame = self->m_queue.dequeue();
            if (!frame.pcm.isEmpty())
                self->m_playedMs[frame.ssrc] = {frame.captureMs, std::chrono::steady_clock::now()};
        }
#ifdef FEATURE_RTC_QOS_TELEMETRY
        remainingFrames = self->m_queue.size();
#endif
    }

    // 帧为空则输出静音
    if (frame.pcm.isEmpty()) {
        self->m_isBuffer.store(false);
        return;
    }

    // 将播放帧送入 AEC 做回声消除参考
    if (self->m_pAudioDsp) {
        self->m_pAudioDsp->pushPlayback(
            reinterpret_cast<const spx_int16_t *>(frame.pcm.constData()));
    }

    // 更新当前播放时间戳（供 Syncer 获取播放位置）
    self->m_currentPlaybackMs.store(frame.captureMs, std::memory_order_release);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    if (StatsCollector::isEnabled())
        StatsCollector::instance()->recordPresentedAudioFrame(
            frame.pcm, frame.captureMs, frame.ssrc);
#endif
#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordFrameRendered(frame.ssrc);
    RtcQosCollector::instance()->setAudioFifoMs(frame.ssrc, remainingFrames * 20);
#endif

    // 将 PCM 混入 SDL 输出缓冲区
    SDL_MixAudioFormat(stream,
                       reinterpret_cast<const Uint8 *>(frame.pcm.constData()),
                       AUDIO_S16LSB, len, SDL_MIX_MAXVOLUME);
}

void AudioPlayback::recvRemoteAudio(QByteArray opusData, qint64 captureMs, unsigned int ssrc)
{
    if (opusData.isEmpty() || ssrc == 0) return;

    AudioDecoder* dec = getOrCreateDecoder(ssrc);
    if (!dec) return;

    m_remoteStreams[ssrc].pendingCaptureMs = captureMs;
    dec->slot_decode(opusData);
}

AudioDecoder* AudioPlayback::getOrCreateDecoder(unsigned int ssrc)
{
    auto it = m_remoteStreams.find(ssrc);
    if (it != m_remoteStreams.end() && it->decoder)
        return it->decoder;

    // 新建解码器
    auto* dec = new AudioDecoder(this);
    if (!dec->init(SAMPLE_RATE, CHANNELS)) {
        TRACE("AUDIO_PLAY Opus解码器创建失败 ssrc=%u", ssrc);
        delete dec;
        return nullptr;
    }

    // 解码完成 → PCM 入队 + 发信号供录制混音
    connect(dec, &AudioDecoder::sig_decodedData, this, &AudioPlayback::onRemotePcmDecoded);

    m_remoteStreams.insert(ssrc, {dec, 0});

    TRACE("AUDIO_PLAY Opus解码器已创建 ssrc=%u", ssrc);
    return dec;
}

void AudioPlayback::onRemotePcmDecoded(QByteArray pcm)
{
    // 从发送者查找对应的 stream 元数据
    auto* dec = qobject_cast<AudioDecoder*>(sender());
    if (!dec) return;

    qint64 captureMs = 0;
    unsigned int ssrc = 0;
    for (auto it = m_remoteStreams.begin(); it != m_remoteStreams.end(); ++it) {
        if (it->decoder == dec) {
            captureMs = it->pendingCaptureMs;
            ssrc = it.key();
            break;
        }
    }

#ifdef FEATURE_RTC_QOS_TELEMETRY
    RtcQosCollector::instance()->recordFrameDecoded(ssrc);
#endif
    pushFrame(pcm, captureMs, ssrc);
    Q_EMIT sig_remotePcmForMix(pcm, ssrc, captureMs);
}

// 返回当前抖动缓冲深度（ms），每帧 20ms @ 960samples/48000Hz
qint64 AudioPlayback::bufferTimeMs() const
{
    QMutexLocker lock(&m_mutex);
    return m_queue.size() * 20;
}

qint64 AudioPlayback::playbackTimeMs(unsigned int ssrc) const
{
    QMutexLocker lock(&m_mutex);
    const auto it = m_playedMs.constFind(ssrc);
    if (it == m_playedMs.constEnd()) return 0;
    const auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - it->playedAt).count();
    // A muted/stalled sender has no live audio clock to synchronize against.
    return ageMs <= CLOCK_FRESHNESS_MS ? it->captureMs : 0;
}

void AudioPlayback::removeStream(unsigned int ssrc)
{
    auto it = m_remoteStreams.find(ssrc);
    if (it != m_remoteStreams.end()) {
        delete it->decoder;
        m_remoteStreams.erase(it);
    }
    QMutexLocker lock(&m_mutex);
    m_playedMs.remove(ssrc);
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue.at(i).ssrc == ssrc) m_queue.removeAt(i);
}
