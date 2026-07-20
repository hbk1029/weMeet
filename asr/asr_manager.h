#ifdef FEATURE_ASR
#pragma once
#include <QObject>
#include <QThread>
#include <QJsonObject>
#include <QJsonDocument>
#include <QByteArray>
#include <QFile>
#include <QDateTime>
#include <memory>
#include <map>
#include "ring_buffer.h"
#include "vad_processor.h"
#include "whisper_engine.h"

class AudioPlayback;

// ASR 总管：管理 VAD 线程 + ASR 线程，提供本地/远端 PCM 入口
class AsrManager : public QObject
{
    Q_OBJECT
public:
    explicit AsrManager(QObject* parent = nullptr);
    ~AsrManager();

    // 启动/停止 ASR（初始化线程）
    bool start();
    void stop();
    bool isRunning() const { return m_running; }

    // 设置本地用户 ID
    void setLocalUserId(int userId) { m_localUserId = userId; }

    // 本地 PCM 输入（meeting_dialog 音频 lambda 调用）
    void feedLocalPcm(const int16_t* pcm, size_t samples);

    // 远端 PCM 输入（sig_remotePcmForMix 回调）
    void feedRemotePcm(const int16_t* pcm, size_t samples,
                       unsigned int ssrc, int userId);

    // 流注册/注销
    void addRemoteStream(unsigned int ssrc, int userId);
    void removeRemoteStream(unsigned int ssrc);

    // 纪要数据（结构化的 ASR 结果集合）
    struct AsrEntry {
        qint64 timestampMs;
        int userId;
        QString text;
    };

signals:
    void sig_asrResultText(QString jsonText);  // 单条 JSON
    void sig_minutesReady(QString filePath);   // 会议纪要文件就绪

private slots:
    void onSpeechSegment(unsigned int ssrc, int userId,
                         QByteArray pcm, qint64 startTimestampMs);
    void onAsrResult(unsigned int ssrc, int userId, QString text,
                     qint64 startMs, qint64 endMs);

private:
    QString formatEntry(int userId, qint64 timestampMs, const QString& text);
    void saveMinutes();

    // 本地流
    std::unique_ptr<RingBuffer> m_localRingBuf;
    unsigned int m_localSsrc = 0;    // 0 表示本地
    int m_localUserId = 0;

    // 远端流
    struct RemoteStream {
        std::unique_ptr<RingBuffer> ringBuf;
        int userId = 0;
    };
    std::map<unsigned int, RemoteStream> m_remoteStreams;

    // Worker 线程
    std::unique_ptr<QThread> m_vadThread;
    std::unique_ptr<QThread> m_asrThread;
    VadProcessor* m_vadProcessor = nullptr;
    WhisperEngine* m_whisperEngine = nullptr;

    // 纪要收集
    QVector<AsrEntry> m_minutes;
    int m_meetingId = 0;
    QElapsedTimer m_sessionClock;

    bool m_running = false;
};

#endif // FEATURE_ASR
