#ifdef FEATURE_ASR
#pragma once
#include <QObject>
#include <QTimer>
#include <QByteArray>
#include <cstdint>
#include <vector>
#include <map>
#include "ring_buffer.h"

struct SpeexPreprocessState_;

// 单个音频流的 VAD 累积状态
struct VadStreamState {
    std::vector<int16_t> buffer;   // 累积的 PCM 样本
    qint64 startTimestampMs = 0;   // 语音段起始时间
    int silenceFrames = 0;         // 连续静音帧数
    bool inSpeech = false;
};

// VAD 处理器：运行在独立 QThread 中，轮询 RingBuffer，检测语音活动
class VadProcessor : public QObject
{
    Q_OBJECT
public:
    explicit VadProcessor(QObject* parent = nullptr);
    ~VadProcessor();

    // 注册/注销流的 RingBuffer
    void addStream(unsigned int ssrc, int userId, RingBuffer* ringBuf);
    void removeStream(unsigned int ssrc);
    void start();
    void stop();

signals:
    // 语音段截断信号：ssrc=0 表示本地
    void sig_speechSegment(unsigned int ssrc, int userId,
                           QByteArray pcm, qint64 startTimestampMs);

private slots:
    void onPollTimer();

private:
    static constexpr int FRAME_SAMPLES = 960;       // 20ms @ 48kHz
    static constexpr int SILENCE_THRESHOLD = 72;    // 1.5s / 20ms ≈ 75帧，取72留余量

    struct PerStream {
        RingBuffer* ringBuf = nullptr;
        int userId = 0;
        VadStreamState state;
    };

    std::map<unsigned int, PerStream> m_streams;
    SpeexPreprocessState_* m_pVadState = nullptr;  // 独立的 VAD 实例
    QTimer* m_pPollTimer = nullptr;
    bool m_running = false;
    int16_t m_frameBuf[960];  // 栈上帧缓冲，避免反复分配
};

#endif // FEATURE_ASR
