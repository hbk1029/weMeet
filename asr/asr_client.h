#pragma once
#include <QObject>
#include <QProcess>
#include <QByteArray>

class AsrClient : public QObject
{
    Q_OBJECT
public:
    explicit AsrClient(QObject* parent = nullptr);
    ~AsrClient();

    void start(const QString& modelPath);                      // 启动 WeMeetAsr.exe 子进程
    void stop();                                                // 关闭 stdin，等待进程退出
    void sendPcm(const int16_t* pcm48k, int samples48k);       // 48kHz 降采样到 16kHz 后写入 stdin
    bool isRunning() const;

signals:
    void sig_partialResult(const QString& text);   // 增量字幕更新
    void sig_finalResult(const QString& text);     // 最终识别句子，用于纪要
    void sig_error(const QString& msg);            // 错误信息
    void sig_stopped();                            // 异步停止完成（进程退出后）

private slots:
    void onStdoutReady();
    void onStderrReady();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

private:
    QProcess*   m_process       = nullptr;
    QByteArray  m_stdoutBuf;       // stdout 行缓冲区，用于逐行解析 JSON
    QByteArray  m_pcmAccumulator;  // PCM 累积缓冲区：48kHz→16kHz 3:1 降采样
};

