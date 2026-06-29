#include "audio_dsp.h"
#include "tracelog.h"
#include <QDebug>
#include <cmath>
#include <cstring>
using namespace std;

// ---- Speex 官方 AGC 参数（保守配置，防止与 AEC 正反馈静音）----
// 原理：AGC 运行在 speex_preprocess_run() 内部，与回声抑制共享状态
// 保守策略：增益上限压到 10dB(3.16x)，攻击慢(6dB/s)，释放快(-40dB/s)
// 避免放大残余回声 → 防止 AEC 滤波器发散 → 防止静音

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

    // ---- 官方 AGC 配置（保守参数）----
    int agcOn     = 1;
    int agcMaxGain = 10;     // 最大增益 10dB（≈3.16x），与旧自研版 3.0x 对齐，防止放大残余回声
    int agcIncr    = 6;      // 增益提升 6dB/s（默认12），慢攻防止 AEC 追不上
    int agcDecr    = -40;    // 增益衰减 -40dB/s（默认），快释防止爆音

    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_AGC, &agcOn);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_AGC_MAX_GAIN, &agcMaxGain);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_AGC_INCREMENT, &agcIncr);
    speex_preprocess_ctl(m_pPre, SPEEX_PREPROCESS_SET_AGC_DECREMENT, &agcDecr);

    m_silence = QByteArray(frameSamples * 2, 0);

    m_playbackBuffer.resize(PLAYBACK_BUFFER_SIZE * frameSamples);
    m_playbackBuffer.fill(0);
    m_writeIndex    = 0;
    m_bufferedCount = 0;

    m_isInit  = true;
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
    speex_preprocess_run(m_pPre, pcm);      // Step 2: 降噪 + 残余回声抑制 + 官方AGC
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
