#include "audio_dsp.h"
#include <QDebug>
#include <cstring>

AudioDsp::AudioDsp(QObject* parent)
    : QObject{parent}, m_isInit(false), m_samples(0), m_cur(0), m_size(0),
      m_pEcho(nullptr), m_pPreprocess(nullptr), m_silence(FRAME_BYTES, 0)
{
}

AudioDsp::~AudioDsp()
{
    destroy();
}

bool AudioDsp::init(int sampleRate, int samples)
{
    m_samples = samples;
    if (m_isInit) {
        qWarning() << "[AudioDsp] 已初始化，先调用 destroy()";
        return false;
    }

    // 初始化环形缓冲
    m_queue.resize(QUEUE_MAX_SIZE * samples);
    m_cur = 0;
    m_size = 0;

    int filterLength = ECHO_TIME_MS * sampleRate / 1000;

    m_pEcho = speex_echo_state_init(samples, filterLength);
    if (!m_pEcho) {
        qWarning() << "[AudioDsp] AEC 创建失败";
        return false;
    }
    speex_echo_ctl(m_pEcho, SPEEX_ECHO_SET_SAMPLING_RATE, &sampleRate);

    m_pPreprocess = speex_preprocess_state_init(samples, sampleRate);
    if (!m_pPreprocess) {
        qWarning() << "[AudioDsp] 预处理创建失败";
        destroy();
        return false;
    }

    // ANS 降噪
    int on  = 1;
    int off = 0;
    int denoise = -10;
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_DENOISE, &on);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &denoise);

    // 回声抑制
    int echoDown = -20;
    int echoMin  = -12;
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_ECHO_STATE, m_pEcho);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &echoDown);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &echoMin);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_VAD, &off);

    // AGC 自动增益（保守参数）
    int maxGain  = 10;
    int gainUp   = 6;
    int gainDown = -40;
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_AGC, &on);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_AGC_MAX_GAIN, &maxGain);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_AGC_INCREMENT, &gainUp);
    speex_preprocess_ctl(m_pPreprocess, SPEEX_PREPROCESS_SET_AGC_DECREMENT, &gainDown);

    m_isInit = true;
    qDebug() << "[AudioDsp] 初始化完成 sr=" << sampleRate << "frame=" << samples
             << "tail=" << filterLength << "buffer=" << QUEUE_MAX_SIZE;
    return true;
}

void AudioDsp::pushPlayback(const spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;
    QMutexLocker lock(&m_mutex);
    int offset = m_cur * m_samples;
    memcpy(&m_queue[offset], pcm, m_samples * sizeof(spx_int16_t));
    m_cur = (m_cur + 1) % QUEUE_MAX_SIZE;
    if (m_size < QUEUE_MAX_SIZE)
        m_size++;
}

void AudioDsp::feedPlaybackToAec()
{
    if (!m_isInit) return;
    QMutexLocker lock(&m_mutex);

    if (m_size > 0) {
        int oldest = (m_cur - m_size + QUEUE_MAX_SIZE) % QUEUE_MAX_SIZE;
        int offset = oldest * m_samples;
        speex_echo_playback(m_pEcho, &m_queue[offset]);
        memset(&m_queue[offset], 0, m_samples * sizeof(spx_int16_t));
        m_size--;
    } else {
        speex_echo_playback(m_pEcho, (spx_int16_t*)m_silence.constData());
    }
}

void AudioDsp::processCapture(spx_int16_t* pcm)
{
    if (!m_isInit || !pcm) return;

    feedPlaybackToAec();
    speex_echo_capture(m_pEcho, pcm, pcm);
    speex_preprocess_run(m_pPreprocess, pcm);
}

void AudioDsp::destroy()
{
    if (m_pPreprocess) {
        speex_preprocess_state_destroy(m_pPreprocess);
        m_pPreprocess = nullptr;
    }
    if (m_pEcho) {
        speex_echo_state_destroy(m_pEcho);
        m_pEcho = nullptr;
    }
    m_isInit = false;
    m_samples = 0;
    qDebug() << "[AudioDsp] 资源已释放";
}
