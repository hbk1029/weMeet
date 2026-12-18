#ifndef AUDIO_PLAYBACK_H
#define AUDIO_PLAYBACK_H

#include <QObject>
#include<QByteArray>
#include<QMutex>
#include<QQueue>
#include<QMap>
#ifdef FEATURE_TEST_AUTOMATION
#include<QTimer>
#endif
#include<atomic>
#include<chrono>

extern "C" {
#include<SDL_audio.h>
}

struct AudioFrame {
    QByteArray pcm;
    qint64 captureMs;
    unsigned int ssrc = 0;
};

class AudioDsp;
class AudioDecoder;

// Per-SSRC 远端音频解码器：每路远端音频流独立 Opus 解码，避免 PLC/FEC 状态污染
struct RemoteAudioStream {
    AudioDecoder* decoder = nullptr;
    qint64 pendingCaptureMs = 0;
};

class AudioPlayback : public QObject
{
    Q_OBJECT
public:
    explicit AudioPlayback(QObject *parent = nullptr);
    ~AudioPlayback();
    static constexpr int SAMPLE_RATE = 48000;
    static constexpr int SAMPLES = 960;
    static constexpr int CHANNELS = 1;
    static constexpr int FRAME_BYTES = 960 * 2;
    static constexpr int QUEUE_MIN = 5;
    static constexpr int QUEUE_MAX = 15;
    bool init();
#ifdef FEATURE_TEST_AUTOMATION
    bool initSynthetic();
#endif
    void destroy();
    void start();
    void stop();
    void setAudioDsp(AudioDsp* dsp);
    void pushFrame(QByteArray pcm, qint64 captureMs,
                   unsigned int ssrc = 0); //帧放入播放队列
    // 接收远端 Opus 编码音频帧 → 按 SSRC 解码 → PCM 入队
    void recvRemoteAudio(QByteArray opusData, qint64 captureMs = 0, unsigned int ssrc = 0);

    // 播放时钟 getter：供 Syncer 获取播放位置和缓冲深度
    qint64 currentPlaybackTimeMs() const { return m_currentPlaybackMs.load(std::memory_order_acquire); }
    qint64 bufferTimeMs() const;
    qint64 playbackTimeMs(unsigned int ssrc) const;
    void removeStream(unsigned int ssrc);
    static constexpr int CLOCK_FRESHNESS_MS = 100;

signals:
    // 远端 Opus 解码为 PCM 后发出，供录制混音和 StatsCollector 统计
    void sig_remotePcmForMix(QByteArray data, unsigned int ssrc, qint64 captureMs);

private slots:
    // AudioDecoder 解码完成 → 将 PCM 入队
    void onRemotePcmDecoded(QByteArray pcm);
#ifdef FEATURE_TEST_AUTOMATION
    void syntheticPlaybackTick();
#endif

private:
    SDL_AudioDeviceID m_device;
    bool m_running;
    mutable QMutex m_mutex;
    QQueue<AudioFrame> m_queue;
    struct PlaybackProgress {
        qint64 captureMs;
        std::chrono::steady_clock::time_point playedAt;
    };
    QMap<unsigned int, PlaybackProgress> m_playedMs;
    std::atomic<bool> m_isBuffer;
    AudioDsp* m_pAudioDsp;
    std::atomic<qint64> m_currentPlaybackMs{0};
#ifdef FEATURE_TEST_AUTOMATION
    QTimer m_syntheticPlaybackTimer;
#endif

    // Per-SSRC Opus 解码器：每路远端音频独立解码，避免跨流 PLC 状态污染
    QMap<unsigned int, RemoteAudioStream> m_remoteStreams;
    AudioDecoder* getOrCreateDecoder(unsigned int ssrc);

    static void SDLCALL playbackCallback(void* userdata, Uint8* stream, int len);
};

#endif // AUDIO_PLAYBACK_H
