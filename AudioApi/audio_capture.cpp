#include "audio_capture.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
using namespace std;

AudioCapture::AudioCapture(QObject *parent)
    : QObject(parent)
{
    // 预分配音频缓冲区：实时 SDL 回调内禁止 malloc
    m_audioBuffer = QByteArray(AUDIO_FRAME_BYTES, Qt::Uninitialized);

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        qDebug() << "[AudioCapture] SDL audio init failed:" << SDL_GetError();
        return;
    }

    SDL_AudioSpec desired;
    SDL_AudioSpec obtained;
    SDL_zero(desired);
    desired.freq     = AUDIO_SAMPLE_RATE;
    desired.format   = AUDIO_S16LSB;
    desired.channels = 1;
    desired.samples  = AUDIO_FRAME_SAMPLES;
    desired.callback = audioCallback;
    desired.userdata = this;

    m_audioDeviceId = SDL_OpenAudioDevice(NULL, 1, &desired, &obtained, 0);
    if (m_audioDeviceId == 0) {
        qDebug() << "[AudioCapture] open device failed:" << SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    if (obtained.samples != AUDIO_FRAME_SAMPLES || obtained.freq != AUDIO_SAMPLE_RATE
        || obtained.channels != 1 || obtained.format != AUDIO_S16LSB) {
        qWarning() << "[AudioCapture] negotiated params mismatch:"
                   << "expected 48000/S16/1/960, got"
                   << obtained.freq << "/" << obtained.format
                   << "/" << static_cast<int>(obtained.channels) << "/" << obtained.samples;
    }
}

AudioCapture::~AudioCapture()
{
    if (m_running) {
        SDL_PauseAudioDevice(m_audioDeviceId, 1);
    }
    if (m_audioDeviceId != 0) {
        SDL_CloseAudioDevice(m_audioDeviceId);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void AudioCapture::audioCallback(void *userdata, Uint8 *stream, int len)
{
    auto* audio = static_cast<AudioCapture*>(userdata);
    if (len < AUDIO_FRAME_BYTES) return;

    audio->m_callbackCount++;
    if (audio->m_callbackCount <= 3)
        TRACE("AUDIO_CAP cb #%d len=%d thread=%lu", audio->m_callbackCount, len, GetCurrentThreadId());

    // DSP 处理：AEC 回声消除 + 降噪（原地修改 PCM）
    if (audio->m_pDSP && audio->m_pDSP->isInit()) {
        audio->m_pDSP->processCapture(reinterpret_cast<spx_int16_t*>(stream));
    }

    // 拷贝到预分配缓冲区，避免实时线程内 malloc
    memcpy(audio->m_audioBuffer.data(), stream, len);

    // 音视频同步：记录采集时间戳
    if (audio->m_pCaptureMs && audio->m_pClock) {
        audio->m_pCaptureMs->store(audio->m_pClock->elapsed(), memory_order_release);
    }

    // emit 触发 Qt 自动深拷贝投递到主线程事件队列
    Q_EMIT audio->sig_sendAudioFrame(audio->m_audioBuffer);

    if (audio->m_callbackCount % 100 == 0)
        TRACE("AUDIO_CAP cb #%d len=%d STATUS=SEND", audio->m_callbackCount, len);
}

void AudioCapture::start()
{
    if (m_running) return;
    SDL_PauseAudioDevice(m_audioDeviceId, 0);
    m_running = true;
}

void AudioCapture::stop()
{
    if (!m_running) return;
    SDL_PauseAudioDevice(m_audioDeviceId, 1);
    m_running = false;
}
