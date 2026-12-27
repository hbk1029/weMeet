#include "audio_playback.h"
#include "audio_dsp.h"
#include "audio_jitter_buffer.h"
#include "common/trace_log.h"
#include <chrono>
#include <cmath>
#include <cstring>

extern "C" {
#include <SDL.h>
}

namespace {

qint64 nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

AudioPlayback::AudioPlayback(QObject* parent)
    : QObject(parent)
{
}

AudioPlayback::~AudioPlayback()
{
    destroy();
}

// 初始化音频播放设备
bool AudioPlayback::init()
{
    if (m_device != 0) {
        TRACE("AUDIO_PLAY init: already initialized");
        return false;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        TRACE("AUDIO_PLAY SDL_InitSubSystem FAIL: %s", SDL_GetError());
        return false;
    }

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

    start();
    return true;
}

void AudioPlayback::destroy()
{
    stop();
    clearStreams();

    if (m_device != 0) {
        SDL_CloseAudioDevice(m_device);
        m_device = 0;
    }

    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void AudioPlayback::start()
{
    if (m_running || m_device == 0) return;
    SDL_PauseAudioDevice(m_device, 0);
    m_running = true;
}

void AudioPlayback::stop()
{
    if (!m_running) return;
    if (m_device != 0) {
        SDL_PauseAudioDevice(m_device, 1);
        SDL_LockAudioDevice(m_device);
    }
    m_running = false;
    {
        QMutexLocker lock(&m_mutex);
        for (auto& kv : m_buffers) {
            if (kv.second) kv.second->reset();
        }
    }
    if (m_device != 0) {
        SDL_UnlockAudioDevice(m_device);
    }
}

void AudioPlayback::setAudioDsp(AudioDsp* dsp)
{
    if (m_device != 0) {
        SDL_LockAudioDevice(m_device);
        m_audioDsp = dsp;
        SDL_UnlockAudioDevice(m_device);
    } else {
        m_audioDsp = dsp;
    }
}

// SDL 音频回调函数：由 SDL 音频线程每 20ms 调用一次，对所有说话人实时混音
void AudioPlayback::playbackCallback(void* userdata, Uint8* stream, int len)
{
    auto* self = reinterpret_cast<AudioPlayback*>(userdata);
    std::memset(stream, 0, len);

    int32_t mixSum[SAMPLES] = {};
    int activeSpeakers = 0;

    {
        QMutexLocker lock(&self->m_mutex);
        for (auto& kv : self->m_buffers) {
            if (!kv.second) continue;
            const QByteArray pcm = kv.second->pop();
            if (pcm.size() != FRAME_BYTES) continue;

            const auto* samples = reinterpret_cast<const int16_t*>(pcm.constData());
            for (int i = 0; i < SAMPLES; ++i) {
                mixSum[i] += samples[i];
            }
            ++activeSpeakers;
        }
    }

    if (activeSpeakers == 0) return;

    QByteArray mixed(FRAME_BYTES, Qt::Uninitialized);
    auto* out = reinterpret_cast<int16_t*>(mixed.data());
    if (activeSpeakers == 1) {
        for (int i = 0; i < SAMPLES; ++i) {
            out[i] = static_cast<int16_t>(mixSum[i]);
        }
    } else {
        // 多人同时说话：用 tanh 软限幅防叠加破音
        for (int i = 0; i < SAMPLES; ++i) {
            out[i] = static_cast<int16_t>(std::tanh(mixSum[i] / 32768.0) * 32767.0);
        }
    }

    if (self->m_audioDsp) {
        self->m_audioDsp->pushPlayback(reinterpret_cast<const spx_int16_t*>(out));
    }

    const int copyBytes = (len < FRAME_BYTES) ? len : FRAME_BYTES;
    std::memcpy(stream, mixed.constData(), copyBytes);
    Q_EMIT self->sig_remoteAudioMixed(mixed);
}

void AudioPlayback::pushPacket(const QByteArray& data, qint64 captureMs, int userId, uint16_t seq)
{
    if (!m_running || data.isEmpty() || userId <= 0) return;

    QMutexLocker lock(&m_mutex);
    auto& buffer = m_buffers[userId];
    if (!buffer) {
        buffer = std::make_unique<AudioJitterBuffer>();
        if (!buffer->init(SAMPLE_RATE, SAMPLES, CHANNELS)) {
            m_buffers.erase(userId);
            TRACE("AUDIO_PLAY AudioJitterBuffer 创建失败 userId=%d", userId);
            return;
        }
        TRACE("AUDIO_PLAY 创建说话人音频缓冲 userId=%d", userId);
    }
    buffer->push(data, captureMs, seq, nowMs());
}

qint64 AudioPlayback::getPlaybackMs(int userId) const
{
    QMutexLocker lock(&m_mutex);
    const auto it = m_buffers.find(userId);
    return (it != m_buffers.end() && it->second) ? it->second->getPlaybackMs() : 0;
}

void AudioPlayback::removeStream(int userId)
{
    QMutexLocker lock(&m_mutex);
    m_buffers.erase(userId);
}

void AudioPlayback::clearStreams()
{
    QMutexLocker lock(&m_mutex);
    m_buffers.clear();
}
