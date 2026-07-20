#ifdef FEATURE_ASR
#include "whisper_engine.h"
#include <QDebug>
#include <QCoreApplication>
#include <vector>
#include <cmath>

// ---- 48kHz → 16kHz 简易重采样（线性插值，因子 ×3）----
static std::vector<float> resample48kTo16k(const int16_t* pcm, size_t samples)
{
    // 降采样因子: 48k / 16k = 3
    std::vector<float> out;
    out.reserve(samples / 3 + 1);
    for (size_t i = 0; i < samples; i += 3) {
        out.push_back(static_cast<float>(pcm[i]) / 32768.0f);
    }
    return out;
}

WhisperEngine::WhisperEngine(QObject* parent)
    : QObject(parent)
{
}

WhisperEngine::~WhisperEngine()
{
    m_running = false;
    m_cond.wakeAll();
}

bool WhisperEngine::init(const QString& modelPath)
{
    Q_UNUSED(modelPath)
    // TODO: whisper.cpp 集成后，调用 whisper_init_from_file()
    // m_pCtx = whisper_init_from_file(modelPath.toUtf8().constData());
    // if (!m_pCtx) { return false; }

    qDebug() << "[WhisperEngine] whisper.cpp 模型未集成，使用占位模式";
    m_initialized = true;  // 占位：不加载模型也允许流程走通
    return true;
}

void WhisperEngine::enqueueSegment(SpeechSegment seg)
{
    {
        QMutexLocker lock(&m_mutex);
        m_queue.enqueue(seg);
    }
    m_cond.wakeOne();
}

void WhisperEngine::requestStop()
{
    m_running = false;
    m_cond.wakeAll();
}

void WhisperEngine::processQueue()
{
    m_running = true;

    while (m_running) {
        SpeechSegment seg;
        {
            QMutexLocker lock(&m_mutex);
            if (m_queue.isEmpty()) {
                m_cond.wait(&m_mutex);
                if (!m_running) break;
                if (m_queue.isEmpty()) continue;
            }
            seg = m_queue.dequeue();
        }

        if (seg.pcm.isEmpty()) continue;

        // 48kHz → 16kHz 重采样
        const int16_t* raw = reinterpret_cast<const int16_t*>(seg.pcm.constData());
        size_t samples = seg.pcm.size() / sizeof(int16_t);
        std::vector<float> audio16k = resample48kTo16k(raw, samples);

        QString text;
        if (m_initialized && m_pCtx) {
            // TODO: whisper.cpp 推理
            // struct whisper_full_params params = whisper_full_default_params(
            //     WHISPER_SAMPLING_GREEDY);
            // params.language = "zh";
            // params.no_timestamps = false;
            // if (whisper_full(m_pCtx, params, audio16k.data(), audio16k.size()) == 0) {
            //     int nSeg = whisper_full_n_segments(m_pCtx);
            //     for (int i = 0; i < nSeg; i++) {
            //         text += whisper_full_get_segment_text(m_pCtx, i);
            //     }
            // }
        } else {
            // 占位模式：输出 PCM 大小作为假文本（调试用）
            text = QString::fromUtf8("[语音段 %1ms, %2 samples]")
                       .arg((seg.endTimestampMs - seg.startTimestampMs))
                       .arg(samples);
        }

        if (!text.isEmpty()) {
            qDebug() << "[WhisperEngine] ASR result: userId=" << seg.userId
                     << "text=" << text;
            Q_EMIT sig_asrResult(seg.ssrc, seg.userId, text.trimmed(),
                                 seg.startTimestampMs, seg.endTimestampMs);
        }
    }

    m_running = false;
}
#endif // FEATURE_ASR
