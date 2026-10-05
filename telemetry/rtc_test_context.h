#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QMutex>
#include <QString>

class RtcTestContext
{
public:
    static RtcTestContext* instance();

    void initialize(const QString& testRunId, const QString& role);
    void setUserId(int userId);
    void setRoomId(int roomId);
    void clearRoom();

    QString newOperationId(const QString& kind) const;
    QJsonObject commonFields() const;

private:
    RtcTestContext() = default;

    mutable QMutex m_mutex;
    QElapsedTimer m_clock;
    QString m_testRunId;
    QString m_sessionId;
    QString m_role;
    int m_userId = 0;
    int m_roomId = 0;
};
