#ifndef AUDIO_DSP_H
#define AUDIO_DSP_H
/* AudioDsp — SpeexDSP 音频处理封装（AEC回声消除 + 降噪 + AGC）
 *
 * 调用流程：
 *   1. init(48000, 960) → 创建 AEC + 预处理
 *   2. 播放线程: pushPlayback(pcm) → 入队环形缓冲
 *   3. 采集线程: processCapture(pcm) → 先取播放缓冲喂 AEC → AEC → 降噪 → AGC
 *   4. 退出时: destroy() → 释放资源
 */

#include <QObject>
#include <QMutex>
#include <QVector>
#include <speex_echo.h>
#include <speex_preprocess.h>

class AudioDsp : public QObject
{
    Q_OBJECT
public:
    explicit AudioDsp(QObject* parent = nullptr);
    ~AudioDsp() override;

    bool init(int sampleRate, int samples);

    // 采集路径：AEC → 降噪 → AGC（原地修改，内部自动消费播放缓冲）
    void processCapture(spx_int16_t* pcm);

    // 播放线程：将远端 PCM 入队环形缓冲（线程安全）
    void pushPlayback(const spx_int16_t* pcm);

    void destroy();

    static constexpr int ECHO_TIME_MS = 500;
    static constexpr int QUEUE_MAX_SIZE = 30;
    static constexpr int FRAME_BYTES = 960 * 2;

private:
    // 采集线程：取缓冲喂 AEC（processCapture 第一步自动调用）
    void feedPlaybackToAec();

    bool m_isInit;
    int m_samples;
    SpeexEchoState*       m_pEcho;
    SpeexPreprocessState* m_pPreprocess;
    QByteArray m_silence;

    // 播放环形缓冲：600ms（AEC 500ms + 抖动余量）
    QVector<spx_int16_t> m_queue;
    int m_cur = 0;
    int m_size = 0;
    QMutex m_mutex;
};

#endif // AUDIO_DSP_H
