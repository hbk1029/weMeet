#pragma once
/* AudioDsp — SpeexDSP 音频处理封装（AEC回声消除 + 降噪 + AGC）
 *
 * 调用流程：
 *   1. init(48000, 960) → 创建 AEC + 预处理
 *   2. 播放线程: pushPlayback(pcm) → 入队环形缓冲
 *   3. 采集线程: processCapture(pcm) → 先取播放缓冲喂 AEC → AEC → 降噪 → AGC
 *   4. 退出时: destroy() → 释放资源
 */

#include <QMutex>
#include <QVector>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>

class AudioDsp
{
public:
    AudioDsp() = default;
    ~AudioDsp();
    AudioDsp(const AudioDsp&) = delete;
    AudioDsp& operator=(const AudioDsp&) = delete;

    bool init(int sampleRate, int samples);

    // 采集路径：AEC → 降噪 → AGC（原地修改，内部自动消费播放缓冲）
    void processCapture(spx_int16_t* pcm);

    // 播放线程：将远端 PCM 入队环形缓冲（线程安全）
    void pushPlayback(const spx_int16_t* pcm);

    void destroy();

    static constexpr int ECHO_TIME_MS     = 500;
    static constexpr int MAX_QUEUE_FRAMES = 30;
    static constexpr int SAMPLE_BYTES     = sizeof(spx_int16_t);

private:
    using Frame = QVector<spx_int16_t>;  // 一帧 16-bit PCM 采样点

    // AEC 参考帧环形队列（存扬声器播出的声音副本，供回声消除使用）
    struct ReferenceQueue {
        QVector<Frame> frames;  // 固定 MAX_QUEUE_FRAMES 格，每格 1 帧
        int head = 0;           // 队头：下一帧从哪格取出（最老的帧）
        int tail = 0;           // 队尾：下一帧往哪格放入
        int size = 0;           // 当前排队帧数（0 = 空，MAX_QUEUE_FRAMES = 满）
    };

    // 采集线程：取缓冲喂 AEC（processCapture 第一步自动调用）
    void feedPlaybackToAec();

    SpeexEchoState*       m_echoState       = nullptr;
    SpeexPreprocessState* m_preprocessState = nullptr;
    int                   m_samples         = 0;
    Frame                 m_silenceFrame;    // 1 帧静音（参考队列空时喂给 AEC）
    Frame                 m_cleanFrame;      // 1 帧临时缓冲（接 AEC 结果再拷回 pcm）
    ReferenceQueue        m_referenceQueue;  // 播放参考环形队列（600ms）
    QMutex m_mutex;
};
