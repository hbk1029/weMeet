#pragma once
/* AudioDSP — SpeexDSP 音频处理封装（AEC回声消除 + 降噪 + AGC）
 *
 * 调用流程：
 *   1. init(48000, 960) → 创建 AEC + 预处理
 *   2. 播放线程: slot_addPlayback(pcm) → 入队环形缓冲
 *   3. 采集线程: processCapture(pcm) → 先取播放缓冲喂 AEC → AEC → 降噪 → AGC
 *   4. 退出时: destroy() → 释放资源
 */

#include <QObject>
#include <QMutex>
#include <QVector>
#include "speex/speex_echo.h"
#include "speex/speex_preprocess.h"

class AudioDSP : public QObject
{
    Q_OBJECT
public:
    explicit AudioDSP(QObject* parent = nullptr);
    ~AudioDSP() override;

    bool init(int sampleRate, int frameSamples);

    // 采集路径：AEC → 降噪 → AGC（原地修改，内部自动消费播放缓冲）
    void processCapture(spx_int16_t* pcm);

    // 播放线程：将远端 PCM 入队环形缓冲（线程安全）
    void slot_addPlayback(const spx_int16_t* pcm);

    // 采集线程：取缓冲喂 AEC（processCapture 第一步自动调用）
    void processPlayback();

    // 往缓冲写入静音帧（远端无音频时补 AEC 回参考）
    void slot_addSilence();

    void reset();
    void destroy();
    bool isInit() const { return m_isInit; }

private:
    SpeexEchoState*       m_pEcho = nullptr;
    SpeexPreprocessState* m_pPre  = nullptr;
    int m_frameSamples = 0;
    int m_sampleRate   = 0;
    bool m_isInit      = false;
    QByteArray m_silence;

    // 自研 AGC：RMS-based，替代 Speex 内置 AGC（与 AEC 组合会静音）
    float m_agcGain = 1.0f;
    void processAgc(spx_int16_t* pcm);

    // 播放环形缓冲：600ms（AEC 500ms + 抖动余量）
    static constexpr int PLAYBACK_BUFFER_SIZE = 30;
    QVector<spx_int16_t> m_playbackBuffer;
    int m_writeIndex  = 0;
    int m_bufferedCount = 0;
    QMutex m_mutex;
};
