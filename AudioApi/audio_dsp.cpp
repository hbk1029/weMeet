#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
#include <cmath>
#include <cstring>
using namespace std;

AudioDSP::AudioDSP(QObject* parent)
    : QObject(parent)
{
}

AudioDSP::~AudioDSP()
{
    destroy();
}

bool AudioDSP::init(int sampleRate, int frameSamples)
{
    if (m_isInit) {
        qWarning() << "[AudioDSP] 已初始化，先调用 destroy() 再重新 init";
        return false;
    }

    m_sampleRate   = sampleRate;
    m_frameSamples = frameSamples;

    // 回声尾长度：500ms（覆盖大房间+音频缓冲延迟，公式: tail_ms * sampleRate / 1000）
    int filterLength = 500 * sampleRate / 1000;

    // 1. 创建回声消除器
    m_pEchoState = speex_echo_state_init(frameSamples, filterLength);
    if (!m_pEchoState) {
        qWarning() << "[AudioDSP] speex_echo_state_init 失败";
        return false;
    }

    // 设置 AEC 采样率
    speex_echo_ctl(m_pEchoState, SPEEX_ECHO_SET_SAMPLING_RATE, &sampleRate);

    // 2. 创建预处理器（降噪 + 残余回声抑制）
    m_pPreState = speex_preprocess_state_init(frameSamples, sampleRate);
    if (!m_pPreState) {
        qWarning() << "[AudioDSP] speex_preprocess_state_init 失败";
        speex_echo_state_destroy(m_pEchoState);
        m_pEchoState = nullptr;
        return false;
    }

    // --- 配置预处理器参数 ---

    int enable = 1;

    // 降噪：10dB 衰减（温和，避免削平语音）
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_DENOISE, &enable);
    int noiseSuppress = -10;
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noiseSuppress);

    // AGC：Speex 内置 AGC 与 AEC 组合使用会静音，暂时禁用，后续自研 AGC 替代

    // 残余回声抑制：增强参数，二次清理 AEC 漏掉的回声
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_ECHO_STATE, m_pEchoState);
    int echoSuppress = -20;   // 残余回声 20dB 衰减（增强）
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &echoSuppress);
    int echoSuppressActive = -12;  // 近端讲话时 12dB 抑制（增强，避免漏回声）
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &echoSuppressActive);

    // 关闭 Speex 自带的 VAD（我们已有 WebRTC VAD，避免双重检测）
    int vadOff = 0;
    speex_preprocess_ctl(m_pPreState, SPEEX_PREPROCESS_SET_VAD, &vadOff);

    // 预分配静音帧
    m_silence = QByteArray(frameSamples * 2, 0);

    // 初始化播放环形缓冲：30 帧（600ms），覆盖 AEC filter 500ms + 缓冲余量
    m_playbackBuf.resize(playbackBufCap * frameSamples);
    m_playbackBuf.fill(0);
    m_pbWriteIdx = 0;
    m_pbFrameCount = 0;

    m_isInit = true;
    m_agcGain = 1.0f;   // AGC 初始增益 = 1（不放大也不衰减）
    qDebug() << "[AudioDSP] 初始化完成 sr=" << sampleRate << "frame=" << frameSamples
             << "tail=" << filterLength << "samples buffer=" << playbackBufCap << "frames";
    return true;
}

// --- 播放线程调用的接口（线程安全）---

void AudioDSP::queuePlayback(const spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;
    QMutexLocker lock(&m_pbMutex);
    int offset = m_pbWriteIdx * m_frameSamples;
    memcpy(&m_playbackBuf[offset], pcm, m_frameSamples * sizeof(spx_int16_t));
    m_pbWriteIdx = (m_pbWriteIdx + 1) % playbackBufCap;
    if (m_pbFrameCount < playbackBufCap)
        m_pbFrameCount++;
}

// --- 采集线程调用的接口（在 processCapture 前自动调用）---

void AudioDSP::feedPlaybackToAec()
{
    if (!m_isInit) return;
    QMutexLocker lock(&m_pbMutex);

    if (m_pbFrameCount > 0) {
        // 消费最旧帧：writeIdx 指向下一个写入位置，最旧帧在 (writeIdx - frameCount + Cap) % Cap
        int oldestIdx = (m_pbWriteIdx - m_pbFrameCount + playbackBufCap) % playbackBufCap;
        int offset = oldestIdx * m_frameSamples;
        speex_echo_playback(m_pEchoState, &m_playbackBuf[offset]);
        memset(&m_playbackBuf[offset], 0, m_frameSamples * sizeof(spx_int16_t));
        m_pbFrameCount--;
    } else {
        // 缓冲为空（远端无音频），喂静音帧避免 AEC 内部缓冲区耗尽
        speex_echo_playback(m_pEchoState, reinterpret_cast<const spx_int16_t*>(m_silence.constData()));
    }
}

void AudioDSP::processCapture(spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;

    // Step 0: 先消费播放缓冲，喂给 AEC 作为回声参考（确保时序：playback 先于 capture）
    feedPlaybackToAec();

    // Step 1: AEC 回声消除（原地输出）
    speex_echo_capture(m_pEchoState, pcm, pcm);

    // Step 2: 预处理器（降噪 + 残余回声抑制），原地修改
    speex_preprocess_run(m_pPreState, pcm);

    // Step 3: 自研 AGC（RMS-based 自动增益控制）
    applyAGC(pcm);
}

// --- 自研 AGC：RMS-based 自动增益控制 ---
// 替代 Speex 内置 AGC，避免与 AEC 组合使用时静音
// 管线位置：AEC → 降噪 → AGC → 编码

void AudioDSP::applyAGC(spx_int16_t* pcm)
{
    constexpr float targetRMS  = 3277.0f;
    constexpr float noiseFloor = 500.0f;
    constexpr float maxGain    = 3.0f;
    constexpr float minGain    = 0.15f;
    constexpr float deadZoneDB = 4.0f;
    constexpr float attack     = 0.015f;
    constexpr float release    = 0.01f;

    // 计算 RMS
    float sumSq = 0.0f;
    for (int i = 0; i < m_frameSamples; i++) {
        float s = static_cast<float>(pcm[i]);
        sumSq += s * s;
    }
    float rms = sqrt(sumSq / m_frameSamples);

    bool needApply = true;

    if (rms < noiseFloor) {
        // 噪声：缓慢回落增益到 1.0
        m_agcGain += (1.0f - m_agcGain) * 0.005f;
        needApply = (m_agcGain < 0.999f || m_agcGain > 1.001f);
    } else {
        // 计算目标增益并钳位
        float desired = targetRMS / rms;
        if (desired < minGain) desired = minGain;
        if (desired > maxGain) desired = maxGain;

        // 方向性平滑（攻快放慢）
        float currentDB = 20.0f * log10(m_agcGain);
        float targetDB  = 20.0f * log10(desired);
        if (fabs(currentDB - targetDB) > deadZoneDB) {
            float coef = (desired > m_agcGain) ? attack : release;
            m_agcGain = (1.0f - coef) * m_agcGain + coef * desired;
        }
        needApply = !(m_agcGain > 0.998f && m_agcGain < 1.002f);
    }

    if (needApply) {
        for (int i = 0; i < m_frameSamples; i++) {
            float s = static_cast<float>(pcm[i]) * m_agcGain;
            if (s > 32767.0f)  s = 32767.0f;
            if (s < -32768.0f) s = -32768.0f;
            pcm[i] = static_cast<spx_int16_t>(s);
        }
    }
}

void AudioDSP::enqueuePlaybackSilence()
{
    if (!m_isInit) return;
    QMutexLocker lock(&m_pbMutex);
    // 推进写指针但不写入数据（缓冲初始化为零=静音）
    m_pbWriteIdx = (m_pbWriteIdx + 1) % playbackBufCap;
    if (m_pbFrameCount < playbackBufCap)
        m_pbFrameCount++;
}

void AudioDSP::reset()
{
    if (!m_isInit) return;

    speex_echo_state_reset(m_pEchoState);
    m_agcGain = 1.0f;  // AGC 增益复位
    // 清空播放环形缓冲
    QMutexLocker lock(&m_pbMutex);
    m_playbackBuf.fill(0);
    m_pbWriteIdx = 0;
    m_pbFrameCount = 0;
    qDebug() << "[AudioDSP] DSP 状态已重置";
}

void AudioDSP::destroy()
{
    if (m_pPreState) {
        speex_preprocess_state_destroy(m_pPreState);
        m_pPreState = nullptr;
    }
    if (m_pEchoState) {
        speex_echo_state_destroy(m_pEchoState);
        m_pEchoState = nullptr;
    }
    m_isInit = false;
    m_frameSamples = 0;
    m_sampleRate = 0;
    qDebug() << "[AudioDSP] DSP 资源已释放";
}
