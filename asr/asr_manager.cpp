#ifdef FEATURE_ASR
#include "asr_manager.h"
#include <QDebug>
#include <QDir>
#include <QStandardPaths>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>

AsrManager::AsrManager(QObject* parent)
    : QObject(parent)
{
    m_localRingBuf = std::make_unique<RingBuffer>();
    m_sessionClock.start();
}

AsrManager::~AsrManager()
{
    stop();
}

bool AsrManager::start()
{
    if (m_running) return true;

    // 创建 VAD 线程 + Worker
    m_vadThread = std::make_unique<QThread>();
    m_vadProcessor = new VadProcessor(nullptr);
    m_vadProcessor->moveToThread(m_vadThread.get());

    // 创建 ASR 线程 + Worker
    m_asrThread = std::make_unique<QThread>();
    m_whisperEngine = new WhisperEngine(nullptr);
    m_whisperEngine->moveToThread(m_asrThread.get());

    // 连接：VAD 产出 → ASR 入队（QueuedConnection 跨线程）
    connect(m_vadProcessor, &VadProcessor::sig_speechSegment,
            this, &AsrManager::onSpeechSegment, Qt::QueuedConnection);
    // 连接：ASR 结果 → 纪要收集
    connect(m_whisperEngine, &WhisperEngine::sig_asrResult,
            this, &AsrManager::onAsrResult, Qt::QueuedConnection);

    // 初始化 whisper 模型
    QString modelPath = QCoreApplication::applicationDirPath() + "/models/ggml-tiny.bin";
    if (!m_whisperEngine->init(modelPath)) {
        qWarning() << "[AsrManager] whisper 模型加载失败:" << modelPath;
    }

    // 启动 ASR 线程（WhisperEngine::processQueue 是主循环）
    connect(m_asrThread.get(), &QThread::started,
            m_whisperEngine, &WhisperEngine::processQueue);
    m_asrThread->start();

    // 启动 VAD 线程
    m_vadThread->start();

    // 注册本地流
    m_vadProcessor->addStream(0, m_localUserId, m_localRingBuf.get());
    m_vadProcessor->start();

    m_running = true;
    m_minutes.clear();
    qDebug() << "[AsrManager] started, localUserId=" << m_localUserId;
    return true;
}

void AsrManager::stop()
{
    if (!m_running) return;

    // 1. 停止 VAD
    if (m_vadProcessor) {
        m_vadProcessor->stop();
    }

    // 2. 停止 ASR 线程
    if (m_whisperEngine) {
        m_whisperEngine->requestStop();  // 先设 m_running=false 并唤醒
        // 发空段兜底唤醒（防止 requestStop 和 wait 之间的窗口期）
        SpeechSegment sentinel;
        m_whisperEngine->enqueueSegment(sentinel);
    }

    m_running = false;

    // 3. 等待线程退出
    if (m_vadThread && m_vadThread->isRunning()) {
        m_vadThread->quit();
        m_vadThread->wait(3000);
    }
    if (m_asrThread && m_asrThread->isRunning()) {
        m_asrThread->quit();
        m_asrThread->wait(5000);
    }

    // 4. 保存纪要
    saveMinutes();

    // 5. 清理
    delete m_vadProcessor;
    m_vadProcessor = nullptr;
    delete m_whisperEngine;
    m_whisperEngine = nullptr;
    m_vadThread.reset();
    m_asrThread.reset();
    m_remoteStreams.clear();

    qDebug() << "[AsrManager] stopped";
}

void AsrManager::feedLocalPcm(const int16_t* pcm, size_t samples)
{
    if (!m_running) return;
    m_localRingBuf->write(pcm, samples);
}

void AsrManager::feedRemotePcm(const int16_t* pcm, size_t samples,
                                unsigned int ssrc, int userId)
{
    if (!m_running) return;
    auto it = m_remoteStreams.find(ssrc);
    if (it == m_remoteStreams.end()) {
        // 新流，自动注册
        addRemoteStream(ssrc, userId);
        it = m_remoteStreams.find(ssrc);
        if (it == m_remoteStreams.end()) return;
    }
    it->second.ringBuf->write(pcm, samples);
}

void AsrManager::addRemoteStream(unsigned int ssrc, int userId)
{
    if (m_remoteStreams.count(ssrc) > 0) return;
    RemoteStream rs;
    rs.ringBuf = std::make_unique<RingBuffer>();
    rs.userId = userId;
    m_remoteStreams[ssrc] = std::move(rs);

    if (m_vadProcessor) {
        m_vadProcessor->addStream(ssrc, userId,
                                  m_remoteStreams[ssrc].ringBuf.get());
    }
}

void AsrManager::removeRemoteStream(unsigned int ssrc)
{
    if (m_vadProcessor) {
        m_vadProcessor->removeStream(ssrc);
    }
    m_remoteStreams.erase(ssrc);
}

void AsrManager::onSpeechSegment(unsigned int ssrc, int userId,
                                  QByteArray pcm, qint64 startTimestampMs)
{
    if (!m_running || !m_whisperEngine) return;

    SpeechSegment seg;
    seg.ssrc = ssrc;
    seg.userId = userId;
    seg.pcm = pcm;
    seg.startTimestampMs = startTimestampMs > 0 ? startTimestampMs
                                                : m_sessionClock.elapsed();
    seg.endTimestampMs = m_sessionClock.elapsed();
    m_whisperEngine->enqueueSegment(seg);
}

void AsrManager::onAsrResult(unsigned int ssrc, int userId, QString text,
                              qint64 startMs, qint64 endMs)
{
    Q_UNUSED(ssrc); Q_UNUSED(endMs);
    if (text.isEmpty()) return;

    AsrEntry entry;
    entry.timestampMs = startMs;
    entry.userId = userId;
    entry.text = text;
    m_minutes.append(entry);

    QString json = formatEntry(userId, startMs, text);
    Q_EMIT sig_asrResultText(json);
}

QString AsrManager::formatEntry(int userId, qint64 timestampMs,
                                 const QString& text)
{
    QJsonObject obj;
    obj["timestamp_ms"] = timestampMs;
    obj["userId"] = userId;
    obj["text"] = text;
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

void AsrManager::saveMinutes()
{
    if (m_minutes.isEmpty()) return;

    QString dir = "C:/temp/";
    QDir().mkpath(dir);
    QString path = dir + QString("meeting_minutes_%1.json")
                          .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));

    QJsonArray arr;
    for (const auto& entry : m_minutes) {
        QJsonObject obj;
        obj["timestamp_ms"] = entry.timestampMs;
        obj["userId"] = entry.userId;
        obj["text"] = entry.text;
        arr.append(obj);
    }

    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QJsonDocument doc(arr);
        file.write(doc.toJson(QJsonDocument::Indented));
        file.close();
        qDebug() << "[AsrManager] 纪要已保存:" << path
                 << "条目数:" << m_minutes.size();
        Q_EMIT sig_minutesReady(path);
    } else {
        qWarning() << "[AsrManager] 纪要保存失败:" << path;
    }
}
#endif // FEATURE_ASR
