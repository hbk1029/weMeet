#ifndef SDL_AUDIO_WRITE_H
#define SDL_AUDIO_WRITE_H

#include <QObject>
#include <QByteArray>
#include <list>
#include <mutex>
#include "audio_common.h"
#include "opus_decoder.h"

extern "C" {
#include <SDL.h>
}

class AudioDSP;

#ifdef USE_SDL2

class SDLAudioWrite : public QObject
{
    Q_OBJECT
public:
    explicit SDLAudioWrite(QObject *parent = nullptr);
    ~SDLAudioWrite();

    void setAudioDSP(AudioDSP* dsp) { m_pDSP = dsp; }
    OpusDecoder* getOpusDecoder() { return m_pOpusDecoder; }

public slots:
    void slot_openAudio();
    void slot_closeAudio();
    void slot_net_rx(const char* data, int len);
    void slot_playAudioFrame(QByteArray recvBuffer);

private:
    static void audioCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_dev;
    AudioDSP* m_pDSP = nullptr;
    bool m_isOpen;
    bool m_isBuffered;  // 预缓冲完成标志，缓冲足够帧后才开始播放
    int m_preBufCount;  // 预缓冲帧计数
    std::list<QByteArray> m_audioQueue;
    std::mutex m_mutex;
    OpusDecoder* m_pOpusDecoder;
    static constexpr int kMaxQueueSize = 15;  // 最大缓冲 15 帧 = 300ms，吸收 TCP 视频帧引发的音频抖动
    static constexpr int kPreBufTarget = 5;   // 预缓冲 5 帧 = 100ms 后才开始播放，避免初始抖动
};

#endif // USE_SDL2
#endif // SDL_AUDIO_WRITE_H
