#ifndef AUDIO_CAPTURE_H
#define AUDIO_CAPTURE_H

#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <atomic>
extern "C" {
#include <SDL_audio.h>
}

class AudioDsp;

class AudioCapture : public QObject
{
    Q_OBJECT
public:
    explicit AudioCapture(QObject *parent = nullptr);
    ~AudioCapture();
    bool init();
    void destroy();

    static constexpr int SAMPLE_RATE = 48000;
    static constexpr int SAMPLES = 960;
    static constexpr int CHANNELS = 1;
    static constexpr int FRAME_BYTES = 960 * 2;

    void start();
    void stop();
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock);
    void setAudioDsp(AudioDsp* dsp);

private:
    SDL_AudioDeviceID m_device;
    QByteArray m_buffer;
    bool m_running;
    AudioDsp* m_pAudioDsp = nullptr;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;

    static void SDLCALL audioCallback(void* userdata, Uint8* stream, int len);

signals:
    void sig_audioFrame(QByteArray frame);
};

#endif // AUDIO_CAPTURE_H
