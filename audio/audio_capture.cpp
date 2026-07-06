#include "audio_capture.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <cstring>

extern "C" {
#include <SDL.h>
}

AudioCapture::AudioCapture(QObject *parent) : QObject{parent},
    m_device(0), m_buffer(FRAME_BYTES, Qt::Uninitialized), m_running(false) {

}

AudioCapture::~AudioCapture()
{
    destroy();
}

bool AudioCapture::init()
{
    // 防止重复初始化
    if (m_device != 0) {
        TRACE("AUDIO_CAP init: already initialized");
        return false;
    }
    // 初始化音频采集子系统
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        TRACE("AUDIO_CAP SDL_InitSubSystem FAIL: %s", SDL_GetError());
        return false;
    }

    // 创建音频采集设备
    SDL_AudioSpec desired;
    SDL_AudioSpec obtained;
    SDL_zero(desired);
    desired.freq     = SAMPLE_RATE;
    desired.format   = AUDIO_S16LSB;
    desired.channels = CHANNELS;
    desired.samples  = SAMPLES;
    desired.callback = audioCallback;
    desired.userdata = this;

    m_device = SDL_OpenAudioDevice(nullptr, 1, &desired, &obtained, 0);
    if (m_device == 0) {
        TRACE("AUDIO_CAP SDL_OpenAudioDevice FAIL: %s", SDL_GetError());
        return false;
    }
    TRACE("AUDIO_CAP init OK: dev=%u freq=%d ch=%d samples=%d",
          m_device, obtained.freq, obtained.channels, obtained.samples);

    // 启动采集
    start();
    return true;
}

void AudioCapture::destroy()
{
    stop();
    if (m_device != 0) {
        SDL_CloseAudioDevice(m_device);
        m_device = 0;
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void AudioCapture::audioCallback(void* userdata, Uint8* stream, int len)
{
    if (len < FRAME_BYTES) return;

    auto* self = static_cast<AudioCapture*>(userdata);
    memcpy(self->m_buffer.data(), stream, FRAME_BYTES);
    Q_EMIT self->sig_audioFrame(QByteArray(self->m_buffer.data(), FRAME_BYTES));
}

void AudioCapture::start()
{
    if (m_running) return;
    SDL_PauseAudioDevice(m_device, 0);
    m_running = true;
}

void AudioCapture::stop()
{
    if (!m_running) return;
    SDL_PauseAudioDevice(m_device, 1);
    m_running = false;
}

void AudioCapture::setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock)
{
    m_pCaptureMs = pCaptureMs;
    m_pClock = pClock;
}

void AudioCapture::setAudioDsp(AudioDsp* dsp)
{
    m_pAudioDsp = dsp;
}
