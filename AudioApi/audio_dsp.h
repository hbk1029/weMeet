#pragma once
/* AudioDSP — SpeexDSP 音频处理封装（AEC回声消除 + 降噪）
 *
 * 依赖：libspeexdsp.dll（speex_echo.h / speex_preprocess.h）
 * 调用流程：
 *   1. init(48000, 960) → 创建 AEC + 预处理状态
 *   2. 播放线程: queuePlayback(farPcm) → 入队环形缓冲
 *   3. 采集线程: processCapture(nearPcm) → 先消费缓冲同步喂 AEC，再 AEC + 降噪
 *   4. 退出时: destroy() → 释放资源
 *
 * 设计要点：播放和采集在不同 SDL 线程，通过环形缓冲同步时序，
 * 确保 speex_echo_playback 总是在 speex_echo_capture 之前调用。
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

    /* 采集路径处理（原地修改），内部自动消费播放缓冲同步 AEC */
    void processCapture(spx_int16_t* pcm);

    /* 播放线程调用：将远端 PCM 入队环形缓冲（线程安全）
     * 仅供 SDL 播放回调使用，不直接调 speex_echo_playback */
    void queuePlayback(const spx_int16_t* pcm);

    /* 采集线程调用：将缓冲中的远端 PCM 喂给 AEC（在 processCapture 前自动调用）
     * 也可在远端静音时外部显式调用补充静音帧 */
    void feedPlaybackToAec();

    /* 往环形缓冲写入静音帧（远端无音频时自动补充，作为 AEC 回声参考） */
    void enqueuePlaybackSilence();

    void reset();
    void destroy();
    bool isInit() const { return m_isInit; }

private:
    SpeexEchoState*       m_pEchoState = nullptr;
    SpeexPreprocessState* m_pPreState  = nullptr;
    int m_frameSamples = 0;
    int m_sampleRate   = 0;
    bool m_isInit      = false;
    QByteArray m_silence;

    // 自研 AGC：RMS-based 自动增益控制，替代 Speex 内置 AGC（与 AEC 组合会静音）
    float m_agcGain = 1.0f;
    void applyAGC(spx_int16_t* pcm);
    // AGC 子步骤
    float computeRms(const spx_int16_t* pcm) const;
    void applyGain(spx_int16_t* pcm, float gain) const;
    void updateAgcGain(float desired);

    // 播放环形缓冲：30 帧（600ms），覆盖 AEC filter 500ms + 缓冲余量
    static constexpr int kPlaybackBufCap = 30;
    QVector<spx_int16_t> m_playbackBuf;
    int m_pbWriteIdx = 0;
    int m_pbFrameCount = 0;  // 缓冲中的帧数
    QMutex m_pbMutex;
};
