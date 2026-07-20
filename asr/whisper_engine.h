#ifdef FEATURE_ASR
#pragma once
#include <QObject>
#include <QQueue>
#include <QMutex>
#include <QWaitCondition>
#include <QByteArray>
#include <QString>

// 语音段数据包（VAD 产出 → ASR 消费）
struct SpeechSegment {
    unsigned int ssrc = 0;
    int userId = 0;
    QByteArray pcm;            // 48kHz S16LE mono PCM
    qint64 startTimestampMs = 0;
    qint64 endTimestampMs = 0;
};

// whisper.cpp 封装：运行在独立 QThread 中，阻塞等待语音段 → 推理 → 产出文本
// 注：whisper.cpp 的 include 在 .cpp 中，头文件不暴露 whisper 类型
class WhisperEngine : public QObject
{
    Q_OBJECT
public:
    explicit WhisperEngine(QObject* parent = nullptr);
    ~WhisperEngine();

    // 初始化：加载模型文件，返回是否成功
    bool init(const QString& modelPath);

signals:
    // 识别结果
    void sig_asrResult(unsigned int ssrc, int userId, QString text,
                       qint64 startMs, qint64 endMs);

public slots:
    // 入队语音段（由 VadProcessor 信号触发，Qt::QueuedConnection 跨线程）
    void enqueueSegment(SpeechSegment seg);

public slots:
    // 主循环：等待队列 → 推理
    void processQueue();
    // 请求停止（线程安全，可在任意线程调用）
    void requestStop();

private:
    bool m_initialized = false;
    bool m_running = false;

    // 推理队列
    QQueue<SpeechSegment> m_queue;
    QMutex m_mutex;
    QWaitCondition m_cond;

    // whisper.cpp 内部状态（不透明指针）
    struct whisper_context* m_pCtx = nullptr;
};

#endif // FEATURE_ASR
