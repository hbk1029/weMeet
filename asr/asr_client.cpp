#include "asr_client.h"
#include "tracelog.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDebug>

AsrClient::AsrClient(QObject* parent)
    : QObject(parent)
{
}

AsrClient::~AsrClient()
{
    shutdown();
}

void AsrClient::start(const QString& modelPath)
{
    // 已运行且未暂停 → 无需操作
    if (isRunning() && !m_paused) {
        TRACE("ASR_CLIENT already running and active, skip");
        return;
    }

    // 已运行但暂停中 → 恢复发 PCM（进程常驻，模型已就绪）
    if (isRunning() && m_paused) {
        m_paused = false;
        TRACE("ASR_CLIENT resumed");
        return;
    }

    // 首次启动：检查可执行文件和模型，启动子进程
    QString exePath = QCoreApplication::applicationDirPath() + "/WeMeetAsr.exe";
    QFileInfo exeInfo(exePath);
    if (!exeInfo.exists()) {
        QString msg = QString("WeMeetAsr.exe 不存在: %1").arg(exePath);
        TRACE("ASR_CLIENT %s", msg.toUtf8().constData());
        Q_EMIT sig_error(msg);
        return;
    }

    // 检查模型文件
    QFileInfo modelInfo(modelPath);
    if (!modelInfo.exists()) {
        QString msg = QString("ASR 模型文件不存在: %1").arg(modelPath);
        TRACE("ASR_CLIENT %s", msg.toUtf8().constData());
        Q_EMIT sig_error(msg);
        return;
    }

    TRACE("ASR_CLIENT starting: %s --model %s",
          exePath.toUtf8().constData(),
          modelPath.toUtf8().constData());

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    connect(m_process, &QProcess::readyReadStandardOutput,
            this, &AsrClient::onStdoutReady);
    connect(m_process, &QProcess::readyReadStandardError,
            this, &AsrClient::onStderrReady);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &AsrClient::onProcessFinished);

    m_process->start(exePath, QStringList() << modelPath);

    if (!m_process->waitForStarted(2000)) {
        QString msg = QString("WeMeetAsr.exe 启动超时 (2s): %1").arg(m_process->errorString());
        TRACE("ASR_CLIENT %s", msg.toUtf8().constData());
        Q_EMIT sig_error(msg);
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
        return;
    }

    m_ready  = false;  // 模型加载中（onStderrReady 检测到 "ASR ready" 后置 true）
    m_paused = false;
    TRACE("ASR_CLIENT started OK, PID=%lld", (long long)m_process->processId());
}

// 暂停 ASR：进程常驻不退出，仅停止发 PCM。下次 start() 即时恢复
void AsrClient::stop()
{
    if (!m_process) return;

    TRACE("ASR_CLIENT pausing");

    // 刷新残留 PCM 到管道
    if (!m_pcmAccumulator.isEmpty()) {
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
    }

    m_paused = true;
    // 不关闭 stdin — 子进程主循环阻塞在 cin.read() 等待下一批数据
}

// 永久关闭：退出会议时调用，杀进程释放 937MB 模型内存
void AsrClient::shutdown()
{
    if (!m_process) return;

    TRACE("ASR_CLIENT shutting down");

    disconnect(m_process, nullptr, this, nullptr);

    // 刷新残留 PCM
    if (!m_pcmAccumulator.isEmpty()) {
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
    }

    m_process->closeWriteChannel();  // 关闭 stdin → 子进程 cin.eof()=true → 主循环退出
    m_process->waitForFinished(3000);
    delete m_process;
    m_process = nullptr;
    m_ready  = false;
    m_paused = false;
    TRACE("ASR_CLIENT shutdown complete");
}

void AsrClient::sendPcm(const int16_t* pcm48k, int samples48k)
{
    // 模型未就绪或已暂停 → 丢弃帧，防止管道写满阻塞主线程
    if (!m_ready || m_paused)
        return;

    if (!m_process || m_process->state() != QProcess::Running)
        return;

    // 3:1 降采样：48kHz → 16kHz，每 3 个样本保留 1 个
    for (int i = 0; i < samples48k; i += 3) {
        const char* sampleBytes = reinterpret_cast<const char*>(&pcm48k[i]);
        m_pcmAccumulator.append(sampleBytes, sizeof(int16_t));
    }

    // 溢出保护：累积超过 10KB 时强制刷新，避免内存无限增长
    const int kMaxAccumulatorSize = 10 * 1024;  // 10KB
    if (m_pcmAccumulator.size() > kMaxAccumulatorSize) {
        TRACE("ASR_CLIENT accumulator overflow %d bytes, force flush",
              m_pcmAccumulator.size());
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
        return;
    }

    // 累积够 1920 字节（960 样本 × 2 字节 = 60ms@16kHz）时写入子进程 stdin
    if (m_pcmAccumulator.size() >= 1920) {
        m_process->write(m_pcmAccumulator);
        m_pcmAccumulator.clear();
    }
}

bool AsrClient::isRunning() const
{
    return m_process && m_process->state() == QProcess::Running;
}

void AsrClient::onStdoutReady()
{
    if (!m_process) return;
    QByteArray raw = m_process->readAllStandardOutput();
    TRACE("ASR_RAW %d bytes: %s", (int)raw.size(),
          raw.left(200).toHex().constData());
    m_stdoutBuf.append(raw);

    while (true) {
        int nlPos = m_stdoutBuf.indexOf('\n');
        if (nlPos < 0)
            break;

        QByteArray line = m_stdoutBuf.left(nlPos).trimmed();
        m_stdoutBuf.remove(0, nlPos + 1);

        // 跳过空行
        if (line.isEmpty())
            continue;

        QJsonParseError parseErr;
        QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
        if (parseErr.error != QJsonParseError::NoError) {
            QString msg = QString("ASR 子进程输出非 JSON: %1 (原始: %2)")
                              .arg(parseErr.errorString())
                              .arg(QString::fromUtf8(line.left(200)));
            qWarning() << "[AsrClient]" << msg;
            Q_EMIT sig_error(msg);
            continue;
        }

        if (!doc.isObject()) {
            Q_EMIT sig_error("ASR 子进程输出非 JSON 对象");
            continue;
        }

        QJsonObject obj = doc.object();
        QString type = obj.value("type").toString();
        QString text = obj.value("text").toString();
        int userId = obj.value("user").toInt(-1);

        if (type == "final") {
            Q_EMIT sig_finalResult(text, userId);
        } else if (type == "diag") {
            TRACE("ASR_DIAG %s", text.toUtf8().constData());
        } else if (type == "error") {
            QString msg = obj.value("message").toString();
            if (msg.isEmpty()) msg = text;
            Q_EMIT sig_error(msg);
        } else {
            TRACE("ASR_CLIENT unknown json type: %s", type.toUtf8().constData());
        }
    }
}

void AsrClient::onStderrReady()
{
    if (!m_process) return;
    QByteArray err = m_process->readAllStandardError();
    TRACE("ASR_STDERR %s", QString::fromUtf8(err).trimmed().toUtf8().constData());

    // 检测模型加载完成标志（WeMeetAsr/main.cpp 输出 "ASR ready" 到 stderr）
    if (!m_ready && err.contains("ASR ready")) {
        m_ready = true;
        TRACE("ASR_CLIENT model ready, PCM valve opened");
        Q_EMIT sig_ready();
    }
}

void AsrClient::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    m_ready  = false;
    m_paused = false;
    m_process->disconnect(this);
    m_process->deleteLater();
    m_process = nullptr;

    if (status == QProcess::CrashExit) {
        QString msg = QString("WeMeetAsr.exe 异常崩溃，exitCode=%1").arg(exitCode);
        TRACE("ASR_CLIENT %s", msg.toUtf8().constData());
        Q_EMIT sig_error(msg);
    } else {
        TRACE("ASR_CLIENT process finished, exitCode=%d", exitCode);
    }
    Q_EMIT sig_stopped();
}
