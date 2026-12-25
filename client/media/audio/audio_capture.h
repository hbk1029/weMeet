#ifndef AUDIO_CAPTURE_H
#define AUDIO_CAPTURE_H

#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <atomic>
#include <cstdint>
extern "C" {
#include <SDL_audio.h>
}

class AudioCapture : public QObject
{
    Q_OBJECT
public:
    explicit AudioCapture(QObject *parent = nullptr);
    ~AudioCapture();
    bool init();
    void destroy();

    static constexpr int SAMPLE_RATE  = 48000;
    static constexpr int SAMPLES      = 960;
    static constexpr int CHANNELS     = 1;
    static constexpr int SAMPLE_BYTES = sizeof(int16_t);
    static constexpr int FRAME_BYTES  = SAMPLES * SAMPLE_BYTES;

    void start();
    void stop();
    void setSessionClock(QElapsedTimer* pClock) { m_pClock.store(pClock); }

private:
    SDL_AudioDeviceID m_device;
    bool m_running;
    std::atomic<QElapsedTimer*> m_pClock{nullptr};

    static void SDLCALL audioCallback(void* userdata, Uint8* stream, int len);

signals:
    void sig_audioFrame(QByteArray frame, qint64 captureMs);
};

#endif // AUDIO_CAPTURE_H
