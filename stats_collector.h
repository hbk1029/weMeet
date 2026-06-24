#ifndef STATS_COLLECTOR_H
#define STATS_COLLECTOR_H

#include <QObject>
#include <QByteArray>
#include <QImage>
#include <QString>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonDocument>
#include <atomic>

// 音视频实时统计采集：信号计数 + JSONL 输出 → Python 仪表盘
// 通过 --stats-dump 命令行开关启用，默认关闭
class StatsCollector : public QObject
{
    Q_OBJECT
public:
    static StatsCollector* instance();
    static void enable(bool on) { s_enabled = on; }
    static bool isEnabled() { return s_enabled; }

    void startSession(const QString& filePath);
    void stopSession();

    // 音频播放队列深度（由外部调用 updateQueueDepth 更新）
    void updateQueueDepth(int depth) { m_audioQueueDepth = depth; }

public slots:
    void onAudioSent(const QByteArray& data);
    void onAudioRecv(const QByteArray& data, unsigned int /*ssrc*/, qint64 /*captureMs*/);
    void onVideoSent(const QByteArray& data, int videoSource);
    void onCameraFrameRecv(const QImage& /*img*/, qint64 /*captureMs*/);
    void onScreenFrameRecv(const QImage& /*img*/, qint64 /*captureMs*/);

private slots:
    void tick();  // 每秒触发：输出 JSONL → 重置计数器

private:
    StatsCollector() { m_timer.setTimerType(Qt::PreciseTimer); }

    static bool s_enabled;

    struct Counter { int packets = 0; qint64 bytes = 0; };
    Counter m_audioSent, m_audioRecv;
    Counter m_cameraSent, m_cameraRecv;
    Counter m_screenSent, m_screenRecv;

    QTimer m_timer;
    QElapsedTimer m_clock;
    QFile m_file;
    QTextStream m_stream;
    std::atomic<int> m_audioQueueDepth{0};
};

#endif // STATS_COLLECTOR_H
