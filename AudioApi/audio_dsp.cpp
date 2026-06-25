#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
#include <cmath>
#include <cstring>
using namespace std;

// ---- AGC 参数 ----
constexpr float AGC_TARGET_RMS  = 3277.0f;   // 目标电平 -20dBFS
constexpr float AGC_NOISE_FLOOR = 500.0f;    // 噪音门限
constexpr float AGC_MAX_GAIN    = 3.0f;      // 最大增益 3x
constexpr float AGC_MIN_GAIN    = 0.15f;     // 最小增益 0.15x
constexpr float AGC_DEAD_ZONE   = 4.0f;      // 死区 ±4dB
constexpr float AGC_ATTACK      = 0.015f;    // 攻击平滑系数
constexpr float AGC_RELEASE     = 0.01f;     // 释放平滑系数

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
        qWarning() << "[AudioDSP] 已初始化，先调用 destroy()";
        return false;
    }

    m_sampleRate   = sampleRate;
    m_frameSamples = frameSamples;

    int filterLength = 500 * sampleRate / 1000;  // 500ms 回声尾

    m_pEcho = speex_echo_state_init(frameSamples, filterLength);
    if (!m_pEcho) {
        qWarning() << "[AudioDSP] speex_echo_state_init 失败";
        return false;
    }
    speex_echo_ctl(m_pEcho, SPEEX_ECHO_SET_SAMPLING_RATE, &sampleRate);

    m_pPre = speex_preprocess_state_init(frameSamples, sampleRate);
    if (!m_pPre) {
        qWarning() << "[AudioDSP] speex_preprocess_state_init 失败";
        speex_echo_state_destroy(m_pEcho);
        m_pEcho = nullptr;
        return false;
    }

    int on  = 1;
    int off = 0;
    int noiseSuppress = -10;
    int echoSuppress  = -20;
    int echoActive    = -12;

    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_DENOISE, &on);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noiseSuppress);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_ECHO_STATE, m_pEcho);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &echoSuppress);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &echoActive);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_VAD, &off);

    m_silence = QByteArray(frameSamples * 2, 0);

    m_playbackBuffer.resize(PLAYBACK_BUFFER_SIZE * frameSamples);
    m_playbackBuffer.fill(0);
    m_writeIndex    = 0;
    m_bufferedCount = 0;

    m_isInit  = true;
    m_agcGain = 1.0f;
    qDebug() << "[AudioDSP] 初始化完成 sr=" << sampleRate << "frame=" << frameSamples
             << "tail=" << filterLength << "buffer=" << PLAYBACK_BUFFER_SIZE;
    return true;
}

void AudioDSP::slot_addPlayback(const spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;
    QMutexLocker lock(&m_mutex);
    int offset = m_writeIndex * m_frameSamples;
    memcpy(&m_playbackBuffer[offset], pcm, m_frameSamples * sizeof(spx_int16_t));
    m_writeIndex = (m_writeIndex + 1) % PLAYBACK_BUFFER_SIZE;
    if (m_bufferedCount < PLAYBACK_BUFFER_SIZE)
        m_bufferedCount++;
}

void AudioDSP::processPlayback()
{
    if (!m_isInit) return;
    QMutexLocker lock(&m_mutex);

    if (m_bufferedCount > 0) {
        int oldest = (m_writeIndex - m_bufferedCount + PLAYBACK_BUFFER_SIZE) % PLAYBACK_BUFFER_SIZE;
        int offset = oldest * m_frameSamples;
        speex_echo_playback(m_pEcho, &m_playbackBuffer[offset]);
        memset(&m_playbackBuffer[offset], 0, m_frameSamples * sizeof(spx_int16_t));
        m_bufferedCount--;
    } else {
        speex_echo_playback(m_pEcho, reinterpret_cast<const spx_int16_t*>(m_silence.constData()));
    }
}

void AudioDSP::processCapture(spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;

    processPlayback();                      // Step 0: 先喂 AEC 播放参考
    speex_echo_capture(m_pEcho, pcm, pcm);  // Step 1: AEC 回声消除
    speex_preprocess_run(m_pPre, pcm);      // Step 2: 降噪 + 残余回声抑制
    processAgc(pcm);                        // Step 3: 自研 AGC
}

void AudioDSP::processAgc(spx_int16_t* pcm)
{
    float sumSq = 0.0f;
    for (int i = 0; i < m_frameSamples; i++) {
        float s = static_cast<float>(pcm[i]);
        sumSq += s * s;
    }
    float rms = sqrt(sumSq / m_frameSamples);

    bool needApply = true;
    if (rms < AGC_NOISE_FLOOR) {
        m_agcGain += (1.0f - m_agcGain) * 0.005f;
        needApply = (m_agcGain < 0.999f || m_agcGain > 1.001f);
    } else {
        float desired = AGC_TARGET_RMS / rms;
        if (desired < AGC_MIN_GAIN) desired = AGC_MIN_GAIN;
        if (desired > AGC_MAX_GAIN) desired = AGC_MAX_GAIN;

        float curDB = 20.0f * log10(m_agcGain);
        float tgtDB = 20.0f * log10(desired);
        if (fabs(curDB - tgtDB) > AGC_DEAD_ZONE) {
            float coef = (desired > m_agcGain) ? AGC_ATTACK : AGC_RELEASE;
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

void AudioDSP::slot_addSilence()
{
    if (!m_isInit) return;
    QMutexLocker lock(&m_mutex);
    m_writeIndex = (m_writeIndex + 1) % PLAYBACK_BUFFER_SIZE;
    if (m_bufferedCount < PLAYBACK_BUFFER_SIZE)
        m_bufferedCount++;
}

void AudioDSP::reset()
{
    if (!m_isInit) return;

    speex_echo_state_reset(m_pEcho);
    m_agcGain = 1.0f;
    QMutexLocker lock(&m_mutex);
    m_playbackBuffer.fill(0);
    m_writeIndex    = 0;
    m_bufferedCount = 0;
    qDebug() << "[AudioDSP] 状态已重置";
}

void AudioDSP::destroy()
{
    if (m_pPre) {
        speex_preprocess_state_destroy(m_pPre);
        m_pPre = nullptr;
    }
    if (m_pEcho) {
        speex_echo_state_destroy(m_pEcho);
        m_pEcho = nullptr;
    }
    m_isInit = false;
    m_frameSamples = 0;
    m_sampleRate = 0;
    qDebug() << "[AudioDSP] 资源已释放";
}
