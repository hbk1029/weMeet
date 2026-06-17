#include "sdl_audio_read.h"
#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
using namespace std;

#ifdef USE_SDL2

SDLAudioRead::SDLAudioRead(QObject *parent)
    : QObject(parent)
    , m_dev(0)
    , m_isOpen(false)
{
    // SDL_InitSubSystem 引用计数，多个音频对象可独立管理生命周期
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        qDebug() << "SDLAudioRead: Failed to initialize SDL audio:" << SDL_GetError();
        return;
    }

    SDL_AudioSpec desiredSpec;
    SDL_AudioSpec obtainedSpec;
    SDL_zero(desiredSpec);
    desiredSpec.freq = 48000;
    desiredSpec.format = AUDIO_S16LSB;
    desiredSpec.channels = 1;
    desiredSpec.samples = 960;
    desiredSpec.callback = audioCallback;
    desiredSpec.userdata = this;

    m_dev = SDL_OpenAudioDevice(NULL, 1, &desiredSpec, &obtainedSpec, 0);
    if (m_dev == 0) {
        qDebug() << "SDLAudioRead: Failed to open audio device:" << SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    if (obtainedSpec.samples != 960 || obtainedSpec.freq != 48000
        || obtainedSpec.channels != 1 || obtainedSpec.format != AUDIO_S16LSB) {
        qWarning() << "[AUDIO_IN] SDL 协商参数与预期不符: expected 48000/S16/1/960"
                   << "got" << obtainedSpec.freq << "/" << obtainedSpec.format
                   << "/" << (int)obtainedSpec.channels << "/" << obtainedSpec.samples;
    }
}

SDLAudioRead::~SDLAudioRead()
{
    if (m_isOpen) {
        SDL_PauseAudioDevice(m_dev, 1);
    }
    if (m_dev != 0) {
        SDL_CloseAudioDevice(m_dev);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void SDLAudioRead::audioCallback(void *userdata, Uint8 *stream, int len)
{
    SDLAudioRead *audio = (SDLAudioRead *)userdata;
    if (len < 1920) return;

    audio->m_cbCount++;
    if (audio->m_cbCount <= 3) TRACE("AUDIO_CAP cb #%d len=%d thread=%lu", audio->m_cbCount, len, GetCurrentThreadId());

    // DSP 处理：AEC 回声消除 + 降噪（原地修改 PCM）
    // feedPlaybackToAec 在 processCapture 内部自动调用，确保播放参考先于采集消费
    if (audio->m_pDSP && audio->m_pDSP->isInit()) {
        audio->m_pDSP->processCapture(reinterpret_cast<spx_int16_t*>(stream));
    }

    if (audio->m_cbCount % 100 == 0)
        TRACE("AUDIO_CAP cb #%d len=%d STATUS=SEND", audio->m_cbCount, len);

    QByteArray sendBuffer((char*)stream, len);
    // 音视频同步：记录采集时间戳
    if (audio->m_pCaptureMs && audio->m_pClock) {
        audio->m_pCaptureMs->store(audio->m_pClock->elapsed(), memory_order_release);
    }
    Q_EMIT audio->sig_sendAudioFrame(sendBuffer);
}

void SDLAudioRead::startAudio()
{
    if (m_isOpen) return;
    SDL_PauseAudioDevice(m_dev, 0);
    m_isOpen = true;
}

void SDLAudioRead::stopAudio()
{
    if (!m_isOpen) return;
    SDL_PauseAudioDevice(m_dev, 1);
    m_isOpen = false;
}

#endif // USE_SDL2
