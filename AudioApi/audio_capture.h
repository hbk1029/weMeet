#pragma once

#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <atomic>
#include "audio_common.h"
using namespace std;

extern "C" {
#include <SDL.h>
}

class AudioDsp;

class AudioCapture : public QObject
{
    Q_OBJECT
public:
    explicit AudioCapture(QObject *parent = nullptr);
    ~AudioCapture();

    void setAudioDsp(AudioDsp* dsp) { m_pAudioDsp = dsp; }
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs;
        m_pClock = pClock;
    }
    void start();
    void stop();

    static constexpr int AUDIO_SAMPLE_RATE  = 48000;
    static constexpr int AUDIO_FRAME_SAMPLES = 960;
    static constexpr int AUDIO_FRAME_BYTES   = AUDIO_FRAME_SAMPLES * 2;  // S16LE = 2 字节/采样

signals:
    void sig_sendAudioFrame(QByteArray data);

private:
    static void audioCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_audioDeviceId = 0;
    AudioDsp* m_pAudioDsp = nullptr;
    bool m_running = false;

    // 预分配缓冲区：实时音频回调内禁止 malloc，在构造时一次性分配
    QByteArray m_audioBuffer;

    int m_callbackCount = 0;

    // 音视频同步：采集时间戳写入位置（由 MeetingDialog 注入）
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer*  m_pClock     = nullptr;
};
