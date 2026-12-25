#pragma once

#include <QObject>
#include <QByteArray>
#include <QMutex>
#include <cstdint>
#include <map>
#include <memory>

extern "C" {
#include <SDL_audio.h>
}

class AudioDsp;
class AudioJitterBuffer;

class AudioPlayback : public QObject
{
    Q_OBJECT
public:
    static constexpr int SAMPLE_RATE  = 48000;
    static constexpr int SAMPLES      = 960;
    static constexpr int CHANNELS     = 1;
    static constexpr int SAMPLE_BYTES = sizeof(int16_t);
    static constexpr int FRAME_BYTES  = SAMPLES * SAMPLE_BYTES;

    explicit AudioPlayback(QObject* parent = nullptr);
    ~AudioPlayback();

    bool init();
    void destroy();
    void start();
    void stop();
    void setAudioDsp(AudioDsp* dsp);

    // 接收远端编码音频包 → 存入该成员的 AudioJitterBuffer，等待播放回调按序解码混音
    void pushPacket(const QByteArray& data, qint64 captureMs, int userId, uint16_t seq);

    // 查询该成员当前播到的音频时间戳（供 Syncer 音画同步，未播/已闭麦返回 0）
    qint64 getPlaybackMs(int userId) const;
    void removeStream(int userId);
    void clearStreams();

signals:
    // 每次播放回调混好一帧远端多人 PCM 后发出，供录制模块与本地麦克风二次混音
    void sig_remoteAudioMixed(QByteArray pcm);

private:
    static void SDLCALL playbackCallback(void* userdata, Uint8* stream, int len);

    SDL_AudioDeviceID m_device   = 0;
    bool              m_running  = false;
    mutable QMutex m_mutex;
    std::map<int, std::unique_ptr<AudioJitterBuffer>> m_buffers;  // userId -> 单路抖动缓冲
    AudioDsp*         m_audioDsp = nullptr;
};
