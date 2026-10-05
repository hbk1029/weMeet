#pragma once

#include <QJsonObject>
#include <QMutex>
#include <QQueue>
#include <QString>
#include <QWaitCondition>

#include <thread>

class RtcEventWriter
{
public:
    RtcEventWriter() = default;
    ~RtcEventWriter();

    bool open(const QString& path, int capacity, QString* error);
    bool enqueue(const QJsonObject& event, bool critical = false);
    void stop();
    quint64 droppedRecords() const;

private:
    struct PendingRecord {
        QByteArray line;
        bool critical = false;
    };

    void run();
    void noteDropLocked(const QJsonObject& source);

    mutable QMutex m_mutex;
    QWaitCondition m_ready;
    QQueue<PendingRecord> m_queue;
    QJsonObject m_pendingDropNotice;
    QString m_path;
    int m_capacity = 0;
    bool m_running = false;
    bool m_stopping = false;
    quint64 m_droppedRecords = 0;
    std::thread m_thread;
};
