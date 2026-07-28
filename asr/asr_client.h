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

    void start(const QString& modelPath);  // 启动进程（首次）/ 恢复发 PCM（已运行）; 模型加载中按钮应禁用
    void stop();                            // 暂停发 PCM，进程常驻不退出
    void shutdown();                        // 永久关闭进程（会议退出时调用）
    void sendPcm(const int16_t* pcm48k, int samples48k);
    bool isRunning() const;                 // 进程是否运行中
    bool isReady() const { return m_ready; } // 模型是否就绪

signals:
    void sig_finalResult(const QString& text, int userId);     // 识别句子，用于纪要+字幕（userId: 说话人标识）
    void sig_ready();                              // 模型加载完成（可开始识别）
    void sig_error(const QString& msg);            // 错误信息
    void sig_stopped();                            // 进程退出（崩溃或 shutdown 后）

private slots:
    void onStdoutReady();
    void onStderrReady();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);

private:
    QProcess*   m_process       = nullptr;
    QByteArray  m_stdoutBuf;
    QByteArray  m_pcmAccumulator;
    bool        m_ready  = false;  // 模型加载完成（stderr 检测到 "ASR ready"）
    bool        m_paused = true;  // 初始暂停，等用户点击"语音识别"才开始
};

