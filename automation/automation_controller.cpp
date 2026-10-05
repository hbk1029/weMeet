#include "automation_controller.h"

#include "kernel.h"
#include "meeting_dialog.h"
#include "stats_collector.h"
#include "telemetry/rtc_event_writer.h"
#include "telemetry/rtc_test_context.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSaveFile>

AutomationController::AutomationController(Kernel* kernel, const QStringList& arguments,
                                           QObject* parent)
    : QObject(parent), m_kernel(kernel), m_arguments(arguments)
{
    m_coordTimer.setInterval(250);
    m_memberTimer.setInterval(200);
    connect(&m_coordTimer, &QTimer::timeout, this, &AutomationController::pollCoordinationFile);
    connect(&m_memberTimer, &QTimer::timeout, this, &AutomationController::pollMembers);
}

AutomationController::~AutomationController()
{
    if (m_eventWriter) m_eventWriter->stop();
}

QString AutomationController::argumentValue(const QString& name) const
{
    const int index = m_arguments.indexOf(name);
    if (index < 0 || index + 1 >= m_arguments.size()) return QString();
    return m_arguments.at(index + 1).trimmed();
}

bool AutomationController::initialize(QString* error)
{
    m_role = argumentValue(QStringLiteral("--role")).toLower();
    m_runId = argumentValue(QStringLiteral("--run-id"));
    m_scenario = argumentValue(QStringLiteral("--scenario"));
    const QString artifactArg = argumentValue(QStringLiteral("--artifact-dir"));
    const QString coordArg = argumentValue(QStringLiteral("--coord-file"));
    m_artifactDir = artifactArg.isEmpty() ? QString() : QDir::cleanPath(artifactArg);
    m_coordFile = coordArg.isEmpty() ? QString() : QDir::cleanPath(coordArg);

    if (m_role != QStringLiteral("host") && m_role != QStringLiteral("guest")) {
        if (error) *error = QStringLiteral("--role must be host or guest");
        return false;
    }
    if (m_runId.isEmpty() || m_artifactDir.isEmpty() || m_coordFile.isEmpty()) {
        if (error) *error = QStringLiteral("--run-id, --artifact-dir and --coord-file are required");
        return false;
    }
    if (m_scenario != QStringLiteral("media_baseline")
            && m_scenario != QStringLiteral("synthetic_baseline")
            && m_scenario != QStringLiteral("synthetic_reconnect")) {
        if (error) *error = QStringLiteral(
                    "--scenario must be media_baseline, synthetic_baseline or synthetic_reconnect");
        return false;
    }

    const bool host = m_role == QStringLiteral("host");
    m_account = qEnvironmentVariable(host ? "WEMEET_TEST_ACCOUNT_HOST" : "WEMEET_TEST_ACCOUNT_GUEST");
    m_password = qEnvironmentVariable(host ? "WEMEET_TEST_PASSWORD_HOST" : "WEMEET_TEST_PASSWORD_GUEST");
    if (m_account.isEmpty() || m_password.isEmpty()) {
        if (error) *error = QStringLiteral("test account environment variables are missing for role %1").arg(m_role);
        return false;
    }

    if (!QDir().mkpath(m_artifactDir)) {
        if (error) *error = QStringLiteral("cannot create artifact directory: %1").arg(m_artifactDir);
        return false;
    }
    RtcTestContext::instance()->initialize(m_runId, m_role);
    m_eventWriter.reset(new RtcEventWriter);
    const QString eventPath = QDir(m_artifactDir).filePath(QStringLiteral("events.jsonl"));
    bool capacityOk = false;
    int queueCapacity = argumentValue(QStringLiteral("--telemetry-queue-capacity")).toInt(&capacityOk);
    if (!capacityOk) queueCapacity = 4096;
    if (!m_eventWriter->open(eventPath, queueCapacity, error)) {
        if (error && error->isEmpty())
            *error = QStringLiteral("cannot create events file: %1").arg(eventPath);
        return false;
    }

    StatsCollector::enable(true);
    StatsCollector::instance()->setOutputPath(
        QDir(m_artifactDir).filePath(QStringLiteral("stats.jsonl")));
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    StatsCollector::instance()->setQualityArtifactDir(m_artifactDir);
#endif
    m_kernel->setAutomationMode(true);
    m_kernel->setAutomationSyntheticMode(m_scenario.startsWith(QStringLiteral("synthetic_")));

    connect(m_kernel, &Kernel::sig_automationLoginResult,
            this, &AutomationController::onLoginResult);
    connect(m_kernel, &Kernel::sig_showMeetingDialog,
            this, &AutomationController::onMeetingReady);
    connect(m_kernel, &Kernel::sig_automationFailure,
            this, &AutomationController::onKernelFailure);
    connect(m_kernel, &Kernel::sig_automationMeetingEnded,
            this, &AutomationController::onMeetingEnded);
    connect(m_kernel, &Kernel::sig_rtcRemoteStreamRegistered,
            this, &AutomationController::onRemoteStreamRegistered);
    connect(m_kernel, &Kernel::sig_rtcFirstRtpSent,
            this, &AutomationController::onFirstRtpSent);
    connect(m_kernel, &Kernel::sig_rtcFirstRtpReceived,
            this, &AutomationController::onFirstRtpReceived);
    connect(m_kernel, &Kernel::sig_rtcReconnectEvent,
            this, &AutomationController::onReconnectEvent);
    return true;
}

void AutomationController::start()
{
    m_clock.start();
    writeEvent(QStringLiteral("process_started"), {
        {QStringLiteral("scenario"), m_scenario},
        {QStringLiteral("pid"), static_cast<double>(QCoreApplication::applicationPid())}
    });

    m_loginOperationId = RtcTestContext::instance()->newOperationId(QStringLiteral("login"));
    writeRtcEvent(QStringLiteral("login_begin"), QStringLiteral("begin"),
                  m_loginOperationId, QJsonObject(), true);

    QTimer::singleShot(10000, this, [this]() {
        if (!m_loggedIn && !m_finished) {
            writeRtcEvent(QStringLiteral("login_failed"), QStringLiteral("timeout"),
                          m_loginOperationId,
                          {{QStringLiteral("error_code"), QStringLiteral("timeout")}}, true);
            m_loginOperationId.clear();
            fail(QStringLiteral("login"), QStringLiteral("timeout"));
        }
    });
    QTimer::singleShot(90000, this, [this]() {
        if (!m_finished) fail(QStringLiteral("scenario"), QStringLiteral("overall_timeout"));
    });
    m_kernel->slot_loginData(m_account, m_password);
}

void AutomationController::writeEvent(const QString& event, const QJsonObject& fields)
{
    writeRtcEvent(event, QStringLiteral("observed"), QString(), fields);
}

void AutomationController::writeRtcEvent(const QString& event, const QString& result,
                                         const QString& operationId,
                                         const QJsonObject& fields, bool critical)
{
    if (!m_eventWriter) return;
    QJsonObject object = RtcTestContext::instance()->commonFields();
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
        object.insert(it.key(), it.value());
    object.insert(QStringLiteral("event"), event);
    object.insert(QStringLiteral("event_name"), event);
    object.insert(QStringLiteral("result"), result);
    object.insert(QStringLiteral("operation_id"), operationId.isEmpty()
                  ? QJsonValue(QJsonValue::Null) : QJsonValue(operationId));
    if (!object.contains(QStringLiteral("error_code")))
        object.insert(QStringLiteral("error_code"), QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("run_id"), m_runId);
    object.insert(QStringLiteral("elapsed_ms"),
                  static_cast<double>(m_clock.isValid() ? m_clock.elapsed() : 0));
    object.insert(QStringLiteral("timestamp_utc"),
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    if (m_meetingReadyAtMs >= 0 && m_clock.isValid()) {
        object.insert(QStringLiteral("meeting_elapsed_ms"),
                      static_cast<double>(m_clock.elapsed() - m_meetingReadyAtMs));
    }
    m_eventWriter->enqueue(object, critical);
}

void AutomationController::onLoginResult(bool success, int userId, const QString& reason)
{
    if (m_finished || m_loggedIn) return;
    if (!success) {
        writeRtcEvent(QStringLiteral("login_failed"), QStringLiteral("failed"),
                      m_loginOperationId,
                      {{QStringLiteral("error_code"), reason}}, true);
        m_loginOperationId.clear();
        fail(QStringLiteral("login"), reason);
        return;
    }
    m_loggedIn = true;
    RtcTestContext::instance()->setUserId(userId);
    writeRtcEvent(QStringLiteral("login_success"), QStringLiteral("success"),
                  m_loginOperationId, QJsonObject(), true);
    m_loginOperationId.clear();
    writeEvent(QStringLiteral("login_ok"), {{QStringLiteral("user_id"), userId}});
    if (m_role == QStringLiteral("host")) {
        QTimer::singleShot(100, this, [this]() {
            beginJoin(QStringLiteral("create"));
            m_kernel->slot_meetingCreate();
        });
        QTimer::singleShot(10000, this, [this]() {
            if (m_meetingId == 0 && !m_finished) {
                failJoin(QStringLiteral("timeout"), QStringLiteral("timeout"));
                fail(QStringLiteral("meeting_create"), QStringLiteral("timeout"));
            }
        });
    } else {
        m_coordTimer.start();
        pollCoordinationFile();
        QTimer::singleShot(15000, this, [this]() {
            if (m_meetingId == 0 && !m_finished) {
                failJoin(QStringLiteral("timeout"), QStringLiteral("timeout"));
                fail(QStringLiteral("meeting_join"), QStringLiteral("timeout"));
            }
        });
    }
}

void AutomationController::beginJoin(const QString& joinMode, int meetingId)
{
    if (!m_joinOperationId.isEmpty()) return;
    m_joinOperationId = RtcTestContext::instance()->newOperationId(QStringLiteral("join"));
    QJsonObject fields{{QStringLiteral("join_mode"), joinMode}};
    if (meetingId > 0) fields.insert(QStringLiteral("requested_room_id"), meetingId);
    writeRtcEvent(QStringLiteral("join_begin"), QStringLiteral("begin"),
                  m_joinOperationId, fields, true);
}

void AutomationController::failJoin(const QString& errorCode, const QString& result)
{
    if (m_joinOperationId.isEmpty()) return;
    writeRtcEvent(QStringLiteral("join_failed"), result, m_joinOperationId,
                  {{QStringLiteral("error_code"), errorCode}}, true);
    m_joinOperationId.clear();
}

bool AutomationController::writeCoordinationFile(int meetingId, QString* error)
{
    QDir().mkpath(QFileInfo(m_coordFile).absolutePath());
    QSaveFile file(m_coordFile);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error) *error = file.errorString();
        return false;
    }
    const QJsonObject object{
        {QStringLiteral("run_id"), m_runId},
        {QStringLiteral("meeting_id"), meetingId}
    };
    file.write(QJsonDocument(object).toJson(QJsonDocument::Compact));
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

void AutomationController::pollCoordinationFile()
{
    if (m_finished || m_role != QStringLiteral("guest") || m_joinRequested) return;
    QFile file(m_coordFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    const QJsonObject object = document.object();
    if (object.value(QStringLiteral("run_id")).toString() != m_runId) return;
    const int meetingId = object.value(QStringLiteral("meeting_id")).toInt();
    if (meetingId <= 0) return;
    m_joinRequested = true;
    m_coordTimer.stop();
    beginJoin(QStringLiteral("join"), meetingId);
    writeEvent(QStringLiteral("meeting_join_requested"),
               {{QStringLiteral("meeting_id"), meetingId}});
    m_kernel->slot_meetingJoinHistory(QString::number(meetingId));
}

void AutomationController::onMeetingReady(int meetingId, bool isCreator)
{
    if (m_finished || m_meetingId != 0) return;
    m_meetingId = meetingId;
    RtcTestContext::instance()->setRoomId(meetingId);
    m_meetingReadyAtMs = m_clock.elapsed();
    m_dialog = m_kernel->automationMeetingDialog();
    if (!m_dialog) {
        fail(QStringLiteral("meeting"), QStringLiteral("dialog_not_created"));
        return;
    }

    connect(m_dialog, &MeetingDialog::sig_automationRecordingStarted, this,
            [this](const QString& path) {
        writeEvent(QStringLiteral("recording_started"),
                   {{QStringLiteral("path"), QDir::toNativeSeparators(path)}});
    });
    connect(m_dialog, &MeetingDialog::sig_automationRecordingStopped, this,
            [this](const QString& path) {
        writeEvent(QStringLiteral("recording_stopped"),
                   {{QStringLiteral("path"), QDir::toNativeSeparators(path)}});
    });

    writeRtcEvent(QStringLiteral("join_success"), QStringLiteral("success"),
                  m_joinOperationId,
                  {{QStringLiteral("join_mode"), isCreator ? QStringLiteral("create")
                                                            : QStringLiteral("join")}}, true);
    m_joinOperationId.clear();
    writeEvent(isCreator ? QStringLiteral("meeting_created") : QStringLiteral("meeting_joined"),
               {{QStringLiteral("meeting_id"), meetingId}});
    m_dialog->automationSetAudio(false);
    m_dialog->automationSetCamera(false);
    m_dialog->automationSetScreen(false);

    if (m_role == QStringLiteral("host")) {
        QString error;
        if (!writeCoordinationFile(meetingId, &error)) {
            fail(QStringLiteral("coordination"), error);
            return;
        }
    }
    m_memberTimer.start();
    QTimer::singleShot(15000, this, [this]() {
        if (!m_memberReady && !m_finished)
            fail(QStringLiteral("members"), QStringLiteral("peer_timeout"));
    });
}

void AutomationController::pollMembers()
{
    if (m_finished || m_memberReady || !m_dialog) return;
    const int participantCount = m_dialog->automationMemberCount();
    if (participantCount < 2) return;
    m_memberReady = true;
    m_memberTimer.stop();
    writeEvent(QStringLiteral("member_ready"), {
        {QStringLiteral("peer_count"), participantCount - 1},
        {QStringLiteral("participant_count"), participantCount}
    });
    if (m_role == QStringLiteral("host")) scheduleHostTimeline();
}

void AutomationController::scheduleHostTimeline()
{
    if (m_scenario == QStringLiteral("synthetic_reconnect")) {
        QTimer::singleShot(0, this, [this]() { setAudio(true); });
        QTimer::singleShot(5000, this, [this]() { setCamera(true); });
        QTimer::singleShot(10000, this, [this]() { setScreen(true); });
        QTimer::singleShot(20000, this, [this]() {
            if (m_finished) return;
            writeEvent(QStringLiteral("reconnect_injected"));
            m_kernel->automationDisconnectTcp();
        });
        QTimer::singleShot(35000, this, &AutomationController::endMeeting);
        return;
    }

    QTimer::singleShot(0, this, [this]() { setAudio(true); });
    QTimer::singleShot(8000, this, [this]() { setCamera(true); });
    QTimer::singleShot(16000, this, [this]() { setScreen(true); });
    QTimer::singleShot(24000, this, &AutomationController::startRecording);
    QTimer::singleShot(32000, this, [this]() { setAudio(false); });
    QTimer::singleShot(36000, this, [this]() { setAudio(true); });
    QTimer::singleShot(39000, this, [this]() { setCamera(false); });
    QTimer::singleShot(42000, this, [this]() { setCamera(true); });
    QTimer::singleShot(47000, this, [this]() { setScreen(false); });
    QTimer::singleShot(48000, this, &AutomationController::stopRecording);
    QTimer::singleShot(49000, this, [this]() { setAudio(false); });
    QTimer::singleShot(51000, this, &AutomationController::endMeeting);
}

void AutomationController::beginPublish(quint32 ssrc, const QString& streamType)
{
    if (ssrc == 0 || m_publishOperations.contains(ssrc)) return;
    PendingMediaOperation operation;
    operation.operationId = RtcTestContext::instance()->newOperationId(QStringLiteral("publish"));
    operation.streamType = streamType;
    m_publishOperations.insert(ssrc, operation);
    writeRtcEvent(QStringLiteral("publish_begin"), QStringLiteral("begin"),
                  operation.operationId,
                  {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                   {QStringLiteral("stream_type"), streamType},
                   {QStringLiteral("direction"), QStringLiteral("send")}}, true);
}

void AutomationController::failPendingPublish(const QString& streamType,
                                              const QString& errorCode)
{
    const QList<quint32> keys = m_publishOperations.keys();
    for (quint32 ssrc : keys) {
        const PendingMediaOperation operation = m_publishOperations.value(ssrc);
        if (operation.streamType != streamType
                && !(streamType == QStringLiteral("camera")
                     && operation.streamType.startsWith(QStringLiteral("camera_")))
                && !(streamType == QStringLiteral("screen")
                     && operation.streamType.startsWith(QStringLiteral("screen_")))) {
            continue;
        }
        writeRtcEvent(QStringLiteral("publish_failed"), QStringLiteral("failed"),
                      operation.operationId,
                      {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                       {QStringLiteral("stream_type"), operation.streamType},
                       {QStringLiteral("direction"), QStringLiteral("send")},
                       {QStringLiteral("error_code"), errorCode}}, true);
        m_publishOperations.remove(ssrc);
    }
}

void AutomationController::setAudio(bool enabled)
{
    if (m_finished) return;
    if (enabled) {
        m_kernel->automationResetFirstRtp(m_kernel->automationAudioSsrc());
        beginPublish(m_kernel->automationAudioSsrc(), QStringLiteral("audio"));
    }
    if (!m_dialog || !m_dialog->automationSetAudio(enabled)) {
        if (enabled) failPendingPublish(QStringLiteral("audio"), QStringLiteral("state_change_failed"));
        fail(QStringLiteral("audio"), QStringLiteral("state_change_failed"));
        return;
    }
    if (!enabled) {
        failPendingPublish(QStringLiteral("audio"), QStringLiteral("stopped_before_first_rtp"));
        writeRtcEvent(QStringLiteral("publish_ended"), QStringLiteral("success"), QString(),
                      {{QStringLiteral("stream_type"), QStringLiteral("audio")},
                       {QStringLiteral("direction"), QStringLiteral("send")}});
    }
    writeEvent(enabled ? QStringLiteral("audio_on") : QStringLiteral("audio_off"));
}

void AutomationController::setCamera(bool enabled)
{
    if (m_finished) return;
    if (enabled) {
        m_kernel->automationResetFirstRtp(m_kernel->automationCameraLowSsrc());
        m_kernel->automationResetFirstRtp(m_kernel->automationCameraHighSsrc());
        beginPublish(m_kernel->automationCameraLowSsrc(), QStringLiteral("camera_low"));
        beginPublish(m_kernel->automationCameraHighSsrc(), QStringLiteral("camera_high"));
    }
    if (!m_dialog || !m_dialog->automationSetCamera(enabled)) {
        if (enabled) failPendingPublish(QStringLiteral("camera"), QStringLiteral("state_change_failed"));
        fail(QStringLiteral("camera"), QStringLiteral("state_change_failed"));
        return;
    }
    if (!enabled) {
        failPendingPublish(QStringLiteral("camera"), QStringLiteral("stopped_before_first_rtp"));
        writeRtcEvent(QStringLiteral("publish_ended"), QStringLiteral("success"), QString(),
                      {{QStringLiteral("stream_type"), QStringLiteral("camera")},
                       {QStringLiteral("direction"), QStringLiteral("send")}});
    }
    writeEvent(enabled ? QStringLiteral("camera_on") : QStringLiteral("camera_off"));
}

void AutomationController::setScreen(bool enabled)
{
    if (m_finished) return;
    if (enabled) {
        m_kernel->automationResetFirstRtp(m_kernel->automationScreenLowSsrc());
        m_kernel->automationResetFirstRtp(m_kernel->automationScreenHighSsrc());
        beginPublish(m_kernel->automationScreenLowSsrc(), QStringLiteral("screen_low"));
        beginPublish(m_kernel->automationScreenHighSsrc(), QStringLiteral("screen_high"));
    }
    if (!m_dialog || !m_dialog->automationSetScreen(enabled)) {
        if (enabled) failPendingPublish(QStringLiteral("screen"), QStringLiteral("state_change_failed"));
        fail(QStringLiteral("screen"), QStringLiteral("state_change_failed"));
        return;
    }
    if (!enabled) {
        failPendingPublish(QStringLiteral("screen"), QStringLiteral("stopped_before_first_rtp"));
        writeRtcEvent(QStringLiteral("publish_ended"), QStringLiteral("success"), QString(),
                      {{QStringLiteral("stream_type"), QStringLiteral("screen")},
                       {QStringLiteral("direction"), QStringLiteral("send")}});
    }
    writeEvent(enabled ? QStringLiteral("screen_on") : QStringLiteral("screen_off"));
}

void AutomationController::startRecording()
{
    if (m_finished || !m_dialog) return;
    const QString path = QDir(m_artifactDir).filePath(QStringLiteral("recording.mp4"));
    if (!m_dialog->automationStartRecording(path)) {
        fail(QStringLiteral("recording"), QStringLiteral("start_failed"));
        return;
    }
    writeEvent(QStringLiteral("recording_start_requested"));
}

void AutomationController::stopRecording()
{
    if (m_finished || !m_dialog || !m_dialog->automationStopRecording()) {
        if (!m_finished) fail(QStringLiteral("recording"), QStringLiteral("stop_failed"));
        return;
    }
    writeEvent(QStringLiteral("recording_stop_requested"));
}

void AutomationController::endMeeting()
{
    if (m_finished) return;
    beginLeave(QStringLiteral("host_end"));
    writeEvent(QStringLiteral("meeting_end_requested"),
               {{QStringLiteral("meeting_id"), m_meetingId}});
    m_kernel->slot_meetingEnd();
    if (m_kernel->automationMeetingId() == 0) completeLeave();
    QTimer::singleShot(1200, this, [this]() { finish(0); });
}

void AutomationController::onKernelFailure(const QString& stage, const QString& reason)
{
    if (stage == QStringLiteral("meeting_create") || stage == QStringLiteral("meeting_join"))
        failJoin(reason);
    fail(stage, reason);
}

void AutomationController::onMeetingEnded()
{
    if (m_finished) return;
    beginLeave(QStringLiteral("remote_meeting_end"));
    writeEvent(QStringLiteral("meeting_ended"),
               {{QStringLiteral("meeting_id"), m_meetingId}});
    completeLeave();
    if (m_role == QStringLiteral("guest")) finish(0);
}

void AutomationController::onRemoteStreamRegistered(quint32 ssrc,
                                                    const QString& streamType,
                                                    int remoteUserId)
{
    if (m_finished || ssrc == 0 || m_subscribeOperations.contains(ssrc)) return;
    PendingMediaOperation operation;
    operation.operationId = RtcTestContext::instance()->newOperationId(QStringLiteral("subscribe"));
    operation.streamType = streamType;
    operation.remoteUserId = remoteUserId;
    m_subscribeOperations.insert(ssrc, operation);
    writeRtcEvent(QStringLiteral("subscribe_begin"), QStringLiteral("begin"),
                  operation.operationId,
                  {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                   {QStringLiteral("stream_type"), streamType},
                   {QStringLiteral("direction"), QStringLiteral("receive")},
                   {QStringLiteral("remote_user_id"), remoteUserId}}, true);
}

void AutomationController::onFirstRtpSent(quint32 ssrc, const QString& streamType)
{
    if (m_finished || !m_publishOperations.contains(ssrc)) return;
    const PendingMediaOperation operation = m_publishOperations.take(ssrc);
    writeRtcEvent(QStringLiteral("first_rtp_sent"), QStringLiteral("success"),
                  operation.operationId,
                  {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                   {QStringLiteral("stream_type"), streamType},
                   {QStringLiteral("direction"), QStringLiteral("send")}}, true);
}

void AutomationController::onFirstRtpReceived(quint32 ssrc,
                                              const QString& streamType,
                                              int remoteUserId)
{
    if (m_finished || ssrc == 0) return;
    if (!m_subscribeOperations.contains(ssrc))
        onRemoteStreamRegistered(ssrc, streamType, remoteUserId);
    if (!m_subscribeOperations.contains(ssrc)) return;
    const PendingMediaOperation operation = m_subscribeOperations.take(ssrc);
    writeRtcEvent(QStringLiteral("first_rtp_received"), QStringLiteral("success"),
                  operation.operationId,
                  {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                   {QStringLiteral("stream_type"), streamType},
                   {QStringLiteral("direction"), QStringLiteral("receive")},
                   {QStringLiteral("remote_user_id"), remoteUserId}}, true);
}

void AutomationController::onReconnectEvent(const QString& state, int attempt,
                                             const QString& reason)
{
    if (m_finished) return;
    if (m_reconnectOperationId.isEmpty()) {
        m_reconnectOperationId = RtcTestContext::instance()->newOperationId(
                    QStringLiteral("reconnect"));
        writeRtcEvent(QStringLiteral("reconnect_begin"), QStringLiteral("begin"),
                      m_reconnectOperationId,
                      {{QStringLiteral("attempt"), attempt}}, true);
    }
    if (state == QStringLiteral("begin")) {
        return;
    } else if (state == QStringLiteral("success")) {
        writeRtcEvent(QStringLiteral("reconnect_success"), QStringLiteral("success"),
                      m_reconnectOperationId,
                      {{QStringLiteral("attempt"), attempt}}, true);
        m_reconnectOperationId.clear();
    } else if (state == QStringLiteral("failed")) {
        writeRtcEvent(QStringLiteral("reconnect_failed"), QStringLiteral("failed"),
                      m_reconnectOperationId,
                      {{QStringLiteral("attempt"), attempt},
                       {QStringLiteral("error_code"), reason}}, true);
        m_reconnectOperationId.clear();
    } else {
        writeRtcEvent(QStringLiteral("reconnect_attempt_failed"),
                      QStringLiteral("observed"), m_reconnectOperationId,
                      {{QStringLiteral("attempt"), attempt},
                       {QStringLiteral("error_code"), reason}});
    }
}

void AutomationController::beginLeave(const QString& trigger)
{
    if (!m_leaveOperationId.isEmpty()) return;
    m_leaveOperationId = RtcTestContext::instance()->newOperationId(QStringLiteral("leave"));
    writeRtcEvent(QStringLiteral("leave_begin"), QStringLiteral("begin"),
                  m_leaveOperationId,
                  {{QStringLiteral("trigger"), trigger}}, true);
}

void AutomationController::completeLeave()
{
    if (m_leaveOperationId.isEmpty()) return;
    writeRtcEvent(QStringLiteral("leave_end"), QStringLiteral("success"),
                  m_leaveOperationId, QJsonObject(), true);
    m_leaveOperationId.clear();
    RtcTestContext::instance()->clearRoom();
}

void AutomationController::closePendingOperations(const QString& errorCode)
{
    if (!m_loginOperationId.isEmpty()) {
        writeRtcEvent(QStringLiteral("login_failed"), QStringLiteral("timeout"),
                      m_loginOperationId,
                      {{QStringLiteral("error_code"), errorCode}}, true);
        m_loginOperationId.clear();
    }
    failJoin(errorCode, QStringLiteral("timeout"));

    const auto publishKeys = m_publishOperations.keys();
    for (quint32 ssrc : publishKeys) {
        const PendingMediaOperation operation = m_publishOperations.take(ssrc);
        writeRtcEvent(QStringLiteral("publish_failed"), QStringLiteral("timeout"),
                      operation.operationId,
                      {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                       {QStringLiteral("stream_type"), operation.streamType},
                       {QStringLiteral("direction"), QStringLiteral("send")},
                       {QStringLiteral("error_code"), errorCode}}, true);
    }
    const auto subscribeKeys = m_subscribeOperations.keys();
    for (quint32 ssrc : subscribeKeys) {
        const PendingMediaOperation operation = m_subscribeOperations.take(ssrc);
        writeRtcEvent(QStringLiteral("subscribe_failed"), QStringLiteral("timeout"),
                      operation.operationId,
                      {{QStringLiteral("ssrc"), static_cast<double>(ssrc)},
                       {QStringLiteral("stream_type"), operation.streamType},
                       {QStringLiteral("direction"), QStringLiteral("receive")},
                       {QStringLiteral("remote_user_id"), operation.remoteUserId},
                       {QStringLiteral("error_code"), errorCode}}, true);
    }
    if (!m_reconnectOperationId.isEmpty()) {
        writeRtcEvent(QStringLiteral("reconnect_failed"), QStringLiteral("timeout"),
                      m_reconnectOperationId,
                      {{QStringLiteral("error_code"), errorCode}}, true);
        m_reconnectOperationId.clear();
    }
}

void AutomationController::fail(const QString& stage, const QString& reason)
{
    if (m_finished) return;
    writeEvent(QStringLiteral("test_failed"), {
        {QStringLiteral("stage"), stage},
        {QStringLiteral("reason"), reason}
    });
    m_finished = true;
    m_coordTimer.stop();
    m_memberTimer.stop();
    closePendingOperations(QStringLiteral("scenario_failed"));
    if (m_dialog && m_dialog->automationIsRecording()) m_dialog->automationStopRecording();
    if (m_kernel->automationMeetingId() != 0) {
        beginLeave(QStringLiteral("scenario_failed"));
        if (m_role == QStringLiteral("host")) m_kernel->slot_meetingEnd();
        else m_kernel->slot_meetingExit();
        completeLeave();
    }
    StatsCollector::instance()->stop();
    writeRtcEvent(QStringLiteral("process_ended"), QStringLiteral("failed"), QString(),
                  {{QStringLiteral("error_code"), reason},
                   {QStringLiteral("exit_code"), 1}}, true);
    if (m_eventWriter) m_eventWriter->stop();
    QCoreApplication::exit(1);
}

void AutomationController::finish(int exitCode)
{
    if (m_finished) return;
    m_finished = true;
    m_coordTimer.stop();
    m_memberTimer.stop();
    closePendingOperations(QStringLiteral("session_ended_before_completion"));
    StatsCollector::instance()->stop();
    writeEvent(QStringLiteral("scenario_complete"),
               {{QStringLiteral("exit_code"), exitCode}});
    writeRtcEvent(QStringLiteral("process_ended"),
                  exitCode == 0 ? QStringLiteral("success") : QStringLiteral("failed"),
                  QString(), {{QStringLiteral("exit_code"), exitCode}}, true);
    if (m_eventWriter) m_eventWriter->stop();
    QCoreApplication::exit(exitCode);
}
