#include "rtc_test_context.h"

#include "network/def.h"
#include "version_info.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonValue>
#include <QMutexLocker>
#include <QUuid>

namespace {
QJsonValue nullableInteger(int value)
{
    return value > 0 ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
}
}

RtcTestContext* RtcTestContext::instance()
{
    static RtcTestContext context;
    return &context;
}

void RtcTestContext::initialize(const QString& testRunId, const QString& role)
{
    QMutexLocker locker(&m_mutex);
    m_testRunId = testRunId;
    m_role = role;
    m_sessionId = QStringLiteral("%1-%2")
            .arg(role, QUuid::createUuid().toString(QUuid::WithoutBraces));
    m_userId = 0;
    m_roomId = 0;
    m_clock.start();
}

void RtcTestContext::setUserId(int userId)
{
    QMutexLocker locker(&m_mutex);
    m_userId = userId;
}

void RtcTestContext::setRoomId(int roomId)
{
    QMutexLocker locker(&m_mutex);
    m_roomId = roomId;
}

void RtcTestContext::clearRoom()
{
    QMutexLocker locker(&m_mutex);
    m_roomId = 0;
}

QString RtcTestContext::newOperationId(const QString& kind) const
{
    return QStringLiteral("%1-%2")
            .arg(kind, QUuid::createUuid().toString(QUuid::WithoutBraces));
}

QJsonObject RtcTestContext::commonFields() const
{
    QMutexLocker locker(&m_mutex);
    const qint64 monotonicUs = m_clock.isValid() ? m_clock.nsecsElapsed() / 1000 : 0;
    const qint64 wallMs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    return {
        {QStringLiteral("schema_version"), QStringLiteral("rtc-test/v1")},
        {QStringLiteral("test_run_id"), m_testRunId},
        {QStringLiteral("session_id"), m_sessionId},
        {QStringLiteral("operation_id"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("room_id"), nullableInteger(m_roomId)},
        {QStringLiteral("user_id"), nullableInteger(m_userId)},
        {QStringLiteral("ssrc"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("stream_type"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("direction"), QStringLiteral("process")},
        {QStringLiteral("event_name"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("monotonic_timestamp_us"), static_cast<double>(monotonicUs)},
        {QStringLiteral("wall_timestamp_ms"), static_cast<double>(wallMs)},
        {QStringLiteral("result"), QStringLiteral("observed")},
        {QStringLiteral("error_code"), QJsonValue(QJsonValue::Null)},
        {QStringLiteral("role"), m_role},
        {QStringLiteral("process_id"), static_cast<double>(QCoreApplication::applicationPid())},
        {QStringLiteral("app_version"), QString::fromLatin1(WeMeetVersion::AppVersion)},
        {QStringLiteral("git_commit"), QString::fromLatin1(WeMeetVersion::GitCommit)},
        {QStringLiteral("protocol_version"), WeMeetVersion::ProtocolVersion}
    };
}
