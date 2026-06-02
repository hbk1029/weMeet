#ifndef SDL_AUDIO_READ_H
#define SDL_AUDIO_READ_H

#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <atomic>
#include "audio_common.h"

extern "C" {
#include <SDL.h>
}

class VadWrapper;
class AudioDSP;

#ifdef USE_SDL2

class SDLAudioRead : public QObject
{
    Q_OBJECT
public:
    explicit SDLAudioRead(QObject *parent = nullptr);
    ~SDLAudioRead();

    void setAudioDSP(AudioDSP* dsp) { m_pDSP = dsp; }
    // 音视频同步：设置采集时间戳写入位置
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

signals:
    void SIG_sendAudioFrame(QByteArray data);

public slots:
    void slot_openAudio();
    void slot_closeAudio();

private:
    static void audioCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_dev;
    AudioDSP* m_pDSP = nullptr;
    bool m_isOpen;
    // 音视频同步：采集时间戳（由 MeetingDialog 注入）
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
#ifdef USE_VAD
    VadWrapper* m_pVad;
#endif
};

#endif // USE_SDL2
#endif // SDL_AUDIO_READ_H
