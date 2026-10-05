#include "rtc_event_writer.h"

#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMutexLocker>

RtcEventWriter::~RtcEventWriter()
{
    stop();
}

bool RtcEventWriter::open(const QString& path, int capacity, QString* error)
{
    stop();
    if (path.isEmpty() || capacity <= 0) {
        if (error) *error = QStringLiteral("invalid event writer path or capacity");
        return false;
    }

    QFile probe(path);
    if (!probe.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        if (error) *error = probe.errorString();
        return false;
    }
    probe.close();

    {
        QMutexLocker locker(&m_mutex);
        m_path = path;
        m_capacity = capacity;
        m_queue.clear();
        m_pendingDropNotice = QJsonObject();
        m_droppedRecords = 0;
        m_stopping = false;
        m_running = true;
    }
    m_thread = std::thread(&RtcEventWriter::run, this);
    return true;
}

bool RtcEventWriter::enqueue(const QJsonObject& event, bool critical)
{
    const QByteArray line = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    QMutexLocker locker(&m_mutex);
    if (!m_running || m_stopping) return false;

    if (m_queue.size() >= m_capacity) {
        int removable = -1;
        if (critical) {
            for (int i = 0; i < m_queue.size(); ++i) {
                if (!m_queue.at(i).critical) {
                    removable = i;
                    break;
                }
            }
        }
        if (removable >= 0) {
            m_queue.removeAt(removable);
            noteDropLocked(event);
        } else {
            noteDropLocked(event);
            m_ready.wakeOne();
            return false;
        }
    }

    m_queue.enqueue({line, critical});
    m_ready.wakeOne();
    return true;
}

void RtcEventWriter::stop()
{
    {
        QMutexLocker locker(&m_mutex);
        if (!m_running && !m_thread.joinable()) return;
        m_stopping = true;
        m_ready.wakeAll();
    }
    if (m_thread.joinable()) m_thread.join();
    QMutexLocker locker(&m_mutex);
    m_running = false;
    m_stopping = false;
}

quint64 RtcEventWriter::droppedRecords() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedRecords;
}

void RtcEventWriter::noteDropLocked(const QJsonObject& source)
{
    ++m_droppedRecords;
    m_pendingDropNotice = source;
    m_pendingDropNotice.insert(QStringLiteral("event"), QStringLiteral("telemetry_queue_drop"));
    m_pendingDropNotice.insert(QStringLiteral("event_name"), QStringLiteral("telemetry_queue_drop"));
    m_pendingDropNotice.insert(QStringLiteral("operation_id"), QJsonValue(QJsonValue::Null));
    m_pendingDropNotice.insert(QStringLiteral("ssrc"), QJsonValue(QJsonValue::Null));
    m_pendingDropNotice.insert(QStringLiteral("stream_type"), QJsonValue(QJsonValue::Null));
    m_pendingDropNotice.insert(QStringLiteral("direction"), QStringLiteral("process"));
    m_pendingDropNotice.insert(QStringLiteral("result"), QStringLiteral("observed"));
    m_pendingDropNotice.insert(QStringLiteral("error_code"), QStringLiteral("queue_full"));
    m_pendingDropNotice.insert(QStringLiteral("telemetry_dropped_records"),
                               static_cast<double>(m_droppedRecords));
    const qint64 wallMs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    m_pendingDropNotice.insert(QStringLiteral("wall_timestamp_ms"), static_cast<double>(wallMs));
    m_pendingDropNotice.insert(QStringLiteral("timestamp_utc"),
                               QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
}

void RtcEventWriter::run()
{
    QFile file(m_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Append)) {
        qCritical().noquote() << "[rtc-telemetry] cannot open" << m_path << file.errorString();
        return;
    }

    for (;;) {
        QByteArray line;
        {
            QMutexLocker locker(&m_mutex);
            while (m_queue.isEmpty() && m_pendingDropNotice.isEmpty() && !m_stopping)
                m_ready.wait(&m_mutex);

            if (!m_pendingDropNotice.isEmpty()) {
                line = QJsonDocument(m_pendingDropNotice).toJson(QJsonDocument::Compact) + '\n';
                m_pendingDropNotice = QJsonObject();
            } else if (!m_queue.isEmpty()) {
                line = m_queue.dequeue().line;
            } else if (m_stopping) {
                break;
            }
        }
        if (!line.isEmpty()) {
            file.write(line);
            // This runs off the media/UI threads. Flush every low-volume event
            // so a process crash does not erase the lifecycle evidence needed
            // to diagnose the failure.
            file.flush();
        }
    }
    file.flush();
    file.close();
}
