#include "stats_collector.h"
#include <QJsonObject>
#include <QJsonDocument>
#include <QDebug>

bool StatsCollector::s_enabled = false;

StatsCollector* StatsCollector::instance()
{
    static StatsCollector inst;
    return &inst;
}

void StatsCollector::start(const QString& filePath)
{
    if (!s_enabled) return;
    m_file.setFileName(filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        qWarning() << "[StatsCollector] 无法创建文件:" << filePath;
        return;
    }
    m_stream.setDevice(&m_file);
    m_clock.start();

    connect(&m_timer, &QTimer::timeout, this, &StatsCollector::tick);
    m_timer.start(1000);

    qDebug() << "[StatsCollector] 会话开始:" << filePath;
}

void StatsCollector::stop()
{
    if (!s_enabled) return;
    m_timer.stop();
    m_timer.disconnect(this);
    if (m_file.isOpen()) {
        m_stream.flush();
        m_file.close();
    }
    qDebug() << "[StatsCollector] 会话结束";
}

// ──── 信号计数槽 ────

void StatsCollector::countSentAudio(const QByteArray& data, qint64 /*captureMs*/)
{
    m_audioSent.packets++;
    m_audioSent.bytes += data.size();
}

void StatsCollector::countReceivedAudio(const QByteArray& data, unsigned int /*ssrc*/, qint64 /*captureMs*/)
{
    m_audioRecv.packets++;
    m_audioRecv.bytes += data.size();
}

void StatsCollector::countSentVideo(const QByteArray& data, int videoSource)
{
    if (videoSource == 0) { // STREAM_CAMERA
        m_cameraSent.packets++;
        m_cameraSent.bytes += data.size();
    } else { // STREAM_SCREEN
        m_screenSent.packets++;
        m_screenSent.bytes += data.size();
    }
}

void StatsCollector::countCameraFrame(YuvFrame /*frame*/, int /*w*/, int /*h*/, qint64 /*captureMs*/)
{
    m_cameraRecv.packets++;
}

void StatsCollector::countScreenFrame(YuvFrame /*frame*/, int /*w*/, int /*h*/, qint64 /*captureMs*/)
{
    m_screenRecv.packets++;
}

// ──── 定时输出 ────

void StatsCollector::tick()
{
    double elapsed = m_clock.elapsed() / 1000.0;

    QJsonObject json;
    json["elapsed"] = elapsed;

    QJsonObject a;
    a["tx_pkts"] = m_audioSent.packets;
    a["tx_kbps"] = m_audioSent.bytes * 8.0 / 1000.0;
    a["rx_pkts"] = m_audioRecv.packets;
    a["rx_kbps"] = m_audioRecv.bytes * 8.0 / 1000.0;
    a["q"] = m_audioQueueDepth.load(std::memory_order_acquire);
    json["audio"] = a;

    QJsonObject c;
    c["tx_fps"] = m_cameraSent.packets;   // 每个编码帧一个 RTP 包（非 FU-A）
    c["tx_kbps"] = m_cameraSent.bytes * 8.0 / 1000.0;
    c["rx_fps"] = m_cameraRecv.packets;
    json["camera"] = c;

    QJsonObject s;
    s["tx_fps"] = m_screenSent.packets;
    s["tx_kbps"] = m_screenSent.bytes * 8.0 / 1000.0;
    s["rx_fps"] = m_screenRecv.packets;
    json["screen"] = s;

    m_stream << QJsonDocument(json).toJson(QJsonDocument::Compact) << "\n";
    m_stream.flush();

    // 清零计数器
    m_audioSent  = {};
    m_audioRecv  = {};
    m_cameraSent = {};
    m_cameraRecv = {};
    m_screenSent = {};
    m_screenRecv = {};
}
