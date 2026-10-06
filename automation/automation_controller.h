#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QStringList>
#include <QTimer>

#include <memory>

class Kernel;
class MeetingDialog;
class RtcEventWriter;

class AutomationController : public QObject
{
    Q_OBJECT
public:
    explicit AutomationController(Kernel* kernel, const QStringList& arguments,
                                  QObject* parent = nullptr);
    ~AutomationController() override;
    bool initialize(QString* error);

public slots:
    void start();

private slots:
    void onLoginResult(bool success, int userId, const QString& reason);
    void onMeetingReady(int meetingId, bool isCreator);
    void pollCoordinationFile();
    void pollMembers();
    void onKernelFailure(const QString& stage, const QString& reason);
    void onMeetingEnded();
    void onRemoteStreamRegistered(quint32 ssrc, const QString& streamType, int remoteUserId);
    void onFirstRtpSent(quint32 ssrc, const QString& streamType);
    void onFirstRtpReceived(quint32 ssrc, const QString& streamType, int remoteUserId);
    void onFirstFrameStage(quint32 ssrc, const QString& stage);
    void onStallEvent(quint32 ssrc, const QString& streamType, const QString& stage,
                      const QString& eventName, double durationMs,
                      bool endedBySession);
    void onReconnectEvent(const QString& state, int attempt, const QString& reason);
    void verifyPresentationProgress();

private:
    struct PendingMediaOperation {
        QString operationId;
        QString streamType;
        int remoteUserId = 0;
        bool firstRtpObserved = false;
        qint64 firstDecodedAtMs = -1;
        int presentationRecoveryAttempts = 0;
    };

    QString argumentValue(const QString& name) const;
    void writeEvent(const QString& event, const QJsonObject& fields = QJsonObject());
    void writeRtcEvent(const QString& event, const QString& result,
                       const QString& operationId = QString(),
                       const QJsonObject& fields = QJsonObject(), bool critical = false);
    void beginJoin(const QString& joinMode, int meetingId = 0);
    void failJoin(const QString& errorCode, const QString& result = QStringLiteral("failed"));
    void beginPublish(quint32 ssrc, const QString& streamType);
    void failPendingPublish(const QString& streamType, const QString& errorCode);
    void closePendingOperations(const QString& errorCode);
    void beginLeave(const QString& trigger);
    void completeLeave();
    bool writeCoordinationFile(int meetingId, QString* error);
    void scheduleHostTimeline();
    void setAudio(bool enabled);
    void setCamera(bool enabled);
    void setScreen(bool enabled);
    void startRecording();
    void stopRecording();
    void endMeeting();
    void fail(const QString& stage, const QString& reason);
    void finish(int exitCode);

    Kernel* m_kernel = nullptr;
    MeetingDialog* m_dialog = nullptr;
    QStringList m_arguments;
    QString m_role;
    QString m_runId;
    QString m_scenario;
    QString m_artifactDir;
    QString m_coordFile;
    QString m_account;
    QString m_password;
    std::unique_ptr<RtcEventWriter> m_eventWriter;
    QElapsedTimer m_clock;
    QTimer m_coordTimer;
    QTimer m_memberTimer;
    QTimer m_presentationTimer;
    qint64 m_meetingReadyAtMs = -1;
    int m_meetingId = 0;
    QString m_loginOperationId;
    QString m_joinOperationId;
    QString m_leaveOperationId;
    QString m_reconnectOperationId;
    QHash<quint32, PendingMediaOperation> m_publishOperations;
    QHash<quint32, PendingMediaOperation> m_subscribeOperations;
    bool m_loggedIn = false;
    bool m_joinRequested = false;
    bool m_memberReady = false;
    bool m_finished = false;
    int m_overallTimeoutMs = 90000;
};
