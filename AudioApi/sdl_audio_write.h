#ifndef SDL_AUDIO_WRITE_H
#define SDL_AUDIO_WRITE_H

#include <QObject>
#include <QByteArray>
#include <list>
#include <mutex>
#include <atomic>
#include "audio_common.h"
#include "opus_decoder.h"
using namespace std;

// 音频帧 + 采集时间戳（音视频同步用）
struct AudioFrame {
    QByteArray pcm;
    qint64 captureMs = 0;
};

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
    // 音视频同步：获取当前播放的音频采集时间戳 ms
    qint64 currentPlaybackTimeMs() const { return m_currentPlaybackMs.load(memory_order_acquire); }
    void startAudio();
    void stopAudio();
    // 音视频同步：接收远端音频（TCP 降级路径传 ssrc=0）
    void recvRemoteAudio(QByteArray data, qint64 captureMs = 0, unsigned int ssrc = 0);

signals:
    // 远端解码 PCM → MeetingDialog 录制混音（携带 SSRC 区分多路说话者）
    void sig_remotePcmForMix(QByteArray pcm, unsigned int ssrc);

public slots:
    void slot_playAudioFrame(QByteArray recvBuffer);

private:
    static void audioCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_dev;
    AudioDSP* m_pDSP = nullptr;
    bool m_isOpen;
    bool m_isBuffered;  // 预缓冲完成标志，缓冲足够帧后才开始播放
    list<AudioFrame> m_audioQueue;  // 音视频同步：PCM + 采集时间戳
    mutex m_mutex;
    OpusDecoder* m_pOpusDecoder;
    // 音视频同步：当前播放帧的采集时间戳 ms（由音频回调更新，主线程读取）
    atomic<qint64> m_currentPlaybackMs{0};
    qint64 m_pendingCaptureMs = 0;  // recvRemoteAudio 设置，slot_playAudioFrame 消费
    unsigned int m_pendingSsrc = 0;  // recvRemoteAudio 设置，slot_playAudioFrame 消费
    int m_rxCount = 0;
    int m_enqCount = 0;
    int m_playCbCount = 0;
    static constexpr int kMaxQueueSize = 15;  // 最大缓冲 15 帧 = 300ms，吸收 TCP 视频帧引发的音频抖动
    static constexpr int kPreBufTarget = 5;   // 预缓冲 5 帧 = 100ms 后才开始播放，避免初始抖动
};

#endif // USE_SDL2
#endif // SDL_AUDIO_WRITE_H
