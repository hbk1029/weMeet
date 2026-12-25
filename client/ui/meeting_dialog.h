#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QImage>
#include <QString>
#include <QTimer>
#include <QWidget>

#include "media/video/video_frame.h"

namespace Ui {
class MeetingDialog;
}

class MeetingMemberList;
class MeetingVideoView;

class MeetingDialog : public QWidget
{
    Q_OBJECT
public:
    explicit MeetingDialog(QWidget* parent = nullptr);
    ~MeetingDialog() override;

    void setLocalUser(int userId, const QString& name);
    void setMeetingInfo(int meetingId, bool isCreator);
    void refreshForRejoin(int meetingId, bool isCreator);

    void addMember(int userId, QString userName, bool isCreator = false);
    void removeMember(int userId);
    void setMemberMuted(int userId, bool muted);
    void setMutedByHost(bool muted);

    void appendSystemMsg(QString msg);
    void appendChatMsg(QString userName, QString content);

    // 媒体画面渲染与状态回调（由 MeetingManager 连接自 MediaSession）
    void onLocalCameraFrame(const QImage& image);
    void onRemoteCameraFrame(int userId, const YuvFrame& yuv, int width, int height);
    void onRemoteCameraRemoved(int userId);
    void onScreenFrame(const YuvFrame& yuv, int width, int height);
    void onRemoteScreenStarted(const QString& sharerName);
    void onRemoteScreenStopped();
    void onLocalScreenStopped();
    void onCameraStartFailed();
    void onRecordingStarted();
    void onRecordingStopped();

signals:
    void sig_meetingExit();
    void sig_meetingEnd();
    void sig_meetingChat(QString content);
    void sig_kickMember(int meetingId, int targetUserId);
    void sig_muteMember(int meetingId, int targetUserId, int isMuted);

    // UI 媒体操作意图（由 MeetingManager 转发给 MediaSession）
    void sig_micMutedChanged(bool muted);
    void sig_cameraToggleRequested(bool enable);
    void sig_screenToggleRequested(bool enable);
    void sig_recordToggleRequested(bool start, QString filePath);

private slots:
    void slot_handleAudio();
    void slot_handleCamera();
    void slot_handleScreen();

    void on_pb_send_clicked();
    void on_pb_exit_clicked();
    void on_pb_endMeeting_clicked();
    void on_pb_copy_clicked();
    void on_pb_record_clicked();
    void on_pb_playRecording_clicked();

    void slot_timerTick();
    void slot_recordTimerTick();

private:
    void resetControlButtons();
    void resetRecordButton();
    void scrollMessagesToBottom();

    Ui::MeetingDialog* ui            = nullptr;
    MeetingVideoView*  m_videoView   = nullptr;
    MeetingMemberList* m_memberList  = nullptr;
    QTimer*            m_timer       = nullptr;
    QTimer*            m_recordTimer = nullptr;
    int                m_elapsedSec  = 0;
    int                m_recordSec   = 0;

    int                m_meetingId   = 0;
    bool               m_isCreator   = false;

    // 底部控制栏按钮状态
    bool               m_cameraOn        = false;
    bool               m_screenOn        = false;
    bool               m_hasRemoteScreen = false;
    QString            m_remoteScreenSharerName;
    bool               m_selfMuted       = true;
    bool               m_mutedByHost     = false;
    bool               m_recording       = false;

protected:
    void closeEvent(QCloseEvent* event) override;
};

#endif // MEETINGDIALOG_H
