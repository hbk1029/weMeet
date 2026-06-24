#ifndef AUDIO_PLAYBACK_H
#define AUDIO_PLAYBACK_H

#include <QObject>
#include <QByteArray>
#include <list>
#include <map>
#include <mutex>
#include <atomic>
#include "audio_common.h"
#include "opus_dec.h"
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

class AudioPlayback : public QObject
{
    Q_OBJECT
public:
    explicit AudioPlayback(QObject *parent = nullptr);
    ~AudioPlayback();

    void setAudioDSP(AudioDSP* dsp) { m_pDSP = dsp; }
    OpusDec* getOpusDecoder() { return m_pOpusDecoder; }
    // 音视频同步：获取当前播放的音频采集时间戳 ms
    qint64 currentPlaybackTimeMs() const { return m_currentPlaybackMs.load(memory_order_acquire); }
    // 音视频同步：当前音频缓冲延迟 ms（已接收但尚未播放的时间跨度）
    // = 最新入队帧的 captureMs - 当前正在播放帧的 captureMs
    qint64 bufferedDelayMs() const {
        qint64 latest = m_latestEnqueuedMs.load(memory_order_acquire);
        qint64 playing = m_currentPlaybackMs.load(memory_order_acquire);
        return latest > playing ? latest - playing : 0;
    }
    void start();
    void stop();
    // 音视频同步：接收远端音频
    // seq: RTP 序列号，用于丢包检测和 FEC 恢复（TCP 降级路径缺省 0 跳过检测）
    void recvRemoteAudio(QByteArray data, qint64 captureMs = 0, unsigned int ssrc = 0,
                         unsigned short seq = 0);

signals:
    // 远端解码 PCM → MeetingDialog 录制混音（携带 SSRC 区分多路说话者）
    void sig_remotePcmForMix(QByteArray pcm, unsigned int ssrc, qint64 captureMs);

public slots:
    // captureMs 由信号携带（消除 m_pendingCaptureMs 竞态），音视频同步+录制混音
    void slot_playAudioFrame(QByteArray recvBuffer, qint64 captureMs);

private:
    static void playbackCallback(void *userdata, Uint8 *stream, int len);

    SDL_AudioDeviceID m_speakerId;
    AudioDSP* m_pDSP = nullptr;
    bool m_running;
    bool m_isBuffered;  // 预缓冲完成标志，缓冲足够帧后才开始播放
    list<AudioFrame> m_playbackQueue;  // 音视频同步：PCM + 采集时间戳
    mutex m_mutex;
    OpusDec* m_pOpusDecoder;
    // 音视频同步：当前播放帧的采集时间戳 ms（由音频回调更新，主线程读取）
    atomic<qint64> m_currentPlaybackMs{0};
    // 音视频同步：最新入队帧的采集时间戳 ms（由主线程更新，音频回调读取）
    atomic<qint64> m_latestEnqueuedMs{0};
    unsigned int m_pendingSsrc = 0;  // recvRemoteAudio 设置，slot_playAudioFrame 消费 → sig_remotePcmForMix
    int m_rxCount = 0;
    int m_enqCount = 0;
    int m_playCbCount = 0;
    // FEC 丢包恢复：每个 SSRC 的上次 RTP 序列号，用于检测 seq 跳变
    map<unsigned int, unsigned short> m_lastSeq;
    // FEC 统计计数器
    int m_fecRecovered = 0;   // 成功恢复的丢包帧数
    int m_silenceInserted = 0; // 无法恢复时插入的静音帧数
    static constexpr size_t kMaxQueueSize = 15;
    static constexpr int kPreBufTarget = 5;
    static constexpr int kFrameSizeBytes = 960 * sizeof(int16_t);
    static constexpr int kFrameDurationMs = 20;
    static constexpr int kSeqWrapThreshold = 32768;

    int checkLoss(unsigned int ssrc, unsigned short seq);
    void insertSilence(int gap, qint64 captureMs);
    void feedAecSilence();
    void feedAecPlayback(const int16_t* pcm, int bytes);
};

#endif // USE_SDL2
#endif // AUDIO_PLAYBACK_H
