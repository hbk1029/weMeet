#ifndef AUDIO_CAPTURE_H
#define AUDIO_CAPTURE_H

#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <atomic>
#include "audio_common.h"
using namespace std;

extern "C" {
#include <SDL.h>
}

class AudioDSP;

#ifdef USE_SDL2

class AudioCapture : public QObject
{
    Q_OBJECT
public:
    explicit AudioCapture(QObject *parent = nullptr);
    ~AudioCapture();

    void setAudioDSP(AudioDSP* dsp) { m_pDSP = dsp; }
    //音视频同步：设置采集时间戳写入位置
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs;
        m_pClock = pClock;
    }
    void start();
    void stop();

signals:
    void sig_sendAudioFrame(QByteArray data);

public slots:

private:
    static void captureCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_micId;
    AudioDSP* m_pDSP = nullptr;
    bool m_running;
    int m_cbCount = 0;
    //音视频同步：采集时间戳（由 MeetingDialog 注入）
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
};

#endif // USE_SDL2
#endif // AUDIO_CAPTURE_H
