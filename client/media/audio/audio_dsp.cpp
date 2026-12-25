#include "audio_dsp.h"
#include "common/trace_log.h"
#include <cstring>

AudioDsp::~AudioDsp()
{
    destroy();
}

bool AudioDsp::init(int sampleRate, int samples)
{
    if (m_echoState || m_preprocessState) {
        TRACE("AUDIO_DSP already initialized");
        return false;
    }
    if (sampleRate <= 0 || samples <= 0) {
        TRACE("AUDIO_DSP invalid args: sr=%d samples=%d", sampleRate, samples);
        return false;
    }

    int filterLength = ECHO_TIME_MS * sampleRate / 1000;

    m_echoState = speex_echo_state_init(samples, filterLength);
    if (!m_echoState) {
        TRACE("AUDIO_DSP AEC create FAIL");
        return false;
    }
    speex_echo_ctl(m_echoState, SPEEX_ECHO_SET_SAMPLING_RATE, &sampleRate);

    m_preprocessState = speex_preprocess_state_init(samples, sampleRate);
    if (!m_preprocessState) {
        TRACE("AUDIO_DSP preprocess create FAIL");
        destroy();
        return false;
    }

    // ANS 降噪
    int on  = 1;
    int off = 0;
    int denoise = -10;
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_DENOISE, &on);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &denoise);

    // 回声抑制
    int echoDown = -20;
    int echoMin  = -12;
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_ECHO_STATE, m_echoState);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &echoDown);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &echoMin);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_VAD, &off);

    // AGC 自动增益（保守参数）
    int maxGain  = 10;
    int gainUp   = 6;
    int gainDown = -40;
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_AGC, &on);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_AGC_MAX_GAIN, &maxGain);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_AGC_INCREMENT, &gainUp);
    speex_preprocess_ctl(m_preprocessState, SPEEX_PREPROCESS_SET_AGC_DECREMENT, &gainDown);

    // 两个实例就绪后再一次性分配全部帧缓冲
    m_samples = samples;
    m_silenceFrame.fill(0, samples);
    m_cleanFrame.resize(samples);
    m_referenceQueue = {};
    m_referenceQueue.frames.resize(MAX_QUEUE_FRAMES);
    for (auto& frame : m_referenceQueue.frames) {
        frame.resize(samples);
    }

    TRACE("AUDIO_DSP init OK: sr=%d samples=%d tail=%d maxQueue=%d",
          sampleRate, samples, filterLength, MAX_QUEUE_FRAMES);
    return true;
}

void AudioDsp::pushPlayback(const spx_int16_t* pcm)
{
    if (!m_echoState || !m_preprocessState || !pcm) return;
    QMutexLocker lock(&m_mutex);
    if (m_referenceQueue.size == MAX_QUEUE_FRAMES) {
        m_referenceQueue.head = (m_referenceQueue.head + 1) % MAX_QUEUE_FRAMES;
    } else {
        ++m_referenceQueue.size;
    }
    std::memcpy(m_referenceQueue.frames[m_referenceQueue.tail].data(),
                pcm, m_samples * SAMPLE_BYTES);
    m_referenceQueue.tail = (m_referenceQueue.tail + 1) % MAX_QUEUE_FRAMES;
}

void AudioDsp::feedPlaybackToAec()
{
    if (!m_echoState || !m_preprocessState) return;
    QMutexLocker lock(&m_mutex);

    if (m_referenceQueue.size > 0) {
        speex_echo_playback(m_echoState,
                            m_referenceQueue.frames[m_referenceQueue.head].constData());
        m_referenceQueue.head = (m_referenceQueue.head + 1) % MAX_QUEUE_FRAMES;
        --m_referenceQueue.size;
    } else {
        speex_echo_playback(m_echoState, m_silenceFrame.constData());
    }
}

void AudioDsp::processCapture(spx_int16_t* pcm)
{
    if (!m_echoState || !m_preprocessState || !pcm) return;

    feedPlaybackToAec();
    speex_echo_capture(m_echoState, pcm, m_cleanFrame.data());
    std::memcpy(pcm, m_cleanFrame.constData(), m_samples * SAMPLE_BYTES);
    speex_preprocess_run(m_preprocessState, pcm);
}

void AudioDsp::destroy()
{
    if (!m_echoState && !m_preprocessState) return;

    if (m_preprocessState) {
        speex_preprocess_state_destroy(m_preprocessState);
        m_preprocessState = nullptr;
    }
    if (m_echoState) {
        speex_echo_state_destroy(m_echoState);
        m_echoState = nullptr;
    }
    m_samples = 0;
    m_silenceFrame.clear();
    m_cleanFrame.clear();
    m_referenceQueue = {};
    TRACE("AUDIO_DSP destroyed");
}
