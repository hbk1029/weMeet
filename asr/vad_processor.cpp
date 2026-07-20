#ifdef FEATURE_ASR
#include "vad_processor.h"
#include <speex/speex_preprocess.h>
#include <QDebug>

VadProcessor::VadProcessor(QObject* parent)
    : QObject(parent)
{
    // 创建独立的 SpeexDSP 预处理器实例（仅启用 VAD）
    m_pVadState = speex_preprocess_state_init(FRAME_SAMPLES, 48000);

    // VAD 开启
    int on = 1;
    speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_SET_VAD, &on);

    // 关闭不需要的功能（AEC/降噪/AGC 由主 AudioDsp 处理）
    int off = 0;
    speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_SET_DENOISE, &off);
    speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_SET_AGC, &off);

    // 轻度降噪辅助 VAD 准确度
    int noiseSuppress = -15;
    speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noiseSuppress);
    speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_SET_DENOISE, &on);

    m_pPollTimer = new QTimer(this);
    connect(m_pPollTimer, &QTimer::timeout, this, &VadProcessor::onPollTimer);
}

VadProcessor::~VadProcessor()
{
    stop();
    if (m_pVadState) {
        speex_preprocess_state_destroy(m_pVadState);
        m_pVadState = nullptr;
    }
}

void VadProcessor::addStream(unsigned int ssrc, int userId, RingBuffer* ringBuf)
{
    PerStream ps;
    ps.ringBuf = ringBuf;
    ps.userId = userId;
    m_streams[ssrc] = ps;
}

void VadProcessor::removeStream(unsigned int ssrc)
{
    auto it = m_streams.find(ssrc);
    if (it != m_streams.end()) {
        // 如果有未完成的语音段，强制截断
        if (it->second.state.inSpeech && !it->second.state.buffer.empty()) {
            QByteArray pcm(reinterpret_cast<const char*>(it->second.state.buffer.data()),
                           it->second.state.buffer.size() * sizeof(int16_t));
            Q_EMIT sig_speechSegment(ssrc, it->second.userId, pcm,
                                     it->second.state.startTimestampMs);
        }
        m_streams.erase(it);
    }
}

void VadProcessor::start()
{
    m_running = true;
    // 每 40ms 轮询一次（2 帧的间隔，兼顾响应与 CPU）
    m_pPollTimer->start(40);
}

void VadProcessor::stop()
{
    m_running = false;
    m_pPollTimer->stop();
    // 截断所有未完成的语音段
    for (auto& pair : m_streams) {
        auto& state = pair.second.state;
        if (state.inSpeech && !state.buffer.empty()) {
            QByteArray pcm(reinterpret_cast<const char*>(state.buffer.data()),
                           state.buffer.size() * sizeof(int16_t));
            Q_EMIT sig_speechSegment(pair.first, pair.second.userId, pcm,
                                     state.startTimestampMs);
        }
        state.buffer.clear();
        state.inSpeech = false;
    }
}

void VadProcessor::onPollTimer()
{
    if (!m_running) return;

    for (auto& pair : m_streams) {
        auto& ps = pair.second;
        if (!ps.ringBuf) continue;

        // 一次处理多帧（40ms = 2帧）
        for (int frame = 0; frame < 2; ++frame) {
            size_t read = ps.ringBuf->read(m_frameBuf, FRAME_SAMPLES);
            if (read < FRAME_SAMPLES) break;  // 数据不足，等下次

            // VAD 检测
            speex_preprocess_run(m_pVadState, m_frameBuf);
            int vadResult = 0;
            speex_preprocess_ctl(m_pVadState, SPEEX_PREPROCESS_GET_VAD, &vadResult);

            auto& state = ps.state;

            if (vadResult == 1) {
                // 语音活动
                if (!state.inSpeech) {
                    // 静音 → 语音：开始新段
                    state.inSpeech = true;
                    state.startTimestampMs = 0;  // TODO: 从 captureMs 传入
                    state.buffer.clear();
                }
                state.silenceFrames = 0;
                state.buffer.insert(state.buffer.end(), m_frameBuf, m_frameBuf + FRAME_SAMPLES);
            } else {
                // 静音
                if (state.inSpeech) {
                    // 仍然累积（短暂停顿不截断）
                    state.buffer.insert(state.buffer.end(), m_frameBuf, m_frameBuf + FRAME_SAMPLES);
                    state.silenceFrames++;

                    if (state.silenceFrames >= SILENCE_THRESHOLD) {
                        // 1.5s 静音 → 截断
                        QByteArray pcm(reinterpret_cast<const char*>(state.buffer.data()),
                                       state.buffer.size() * sizeof(int16_t));
                        Q_EMIT sig_speechSegment(pair.first, ps.userId, pcm,
                                                 state.startTimestampMs);
                        state.buffer.clear();
                        state.inSpeech = false;
                        state.silenceFrames = 0;
                    }
                }
                // 不在语音中：丢弃静音帧
            }
        }
    }
}
#endif // FEATURE_ASR
