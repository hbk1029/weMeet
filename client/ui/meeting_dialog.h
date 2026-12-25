#ifndef MEETINGDIALOG_H
#define MEETINGDIALOG_H

#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <map>
#include <set>

#include "media/video/renderer.h"
#include "media/video/video_frame.h"

namespace Ui {
class MeetingDialog;
}

// 摄像头 UI 卡片（本地和远端共用，纯视图对象）
struct CameraCard {
    QWidget* widget = nullptr;
    Renderer* renderer = nullptr;
};

class MeetingDialog : public QWidget
{
    Q_OBJECT
public:
    explicit MeetingDialog(QWidget* parent = nullptr);
    ~MeetingDialog() override;

    void setMeetingInfo(int meetingId, bool isCreator);
    void refreshForRejoin(int meetingId, bool isCreator);
    void setUserName(const QString& name);

    void addMember(int userId, QString userName, bool isCreator = false);
    void removeMember(int userId);
    QString memberName(int userId) const;
    void setMemberMuted(int userId, bool muted);
    void setMutedByHost(bool muted);

    void appendSystemMsg(QString msg);
    void appendChatMsg(int userId, QString userName, QString content);

    // 媒体画面渲染与状态回调（由 Kernel 连接自 MediaSession）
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

    // UI 媒体操作意图（由 Kernel 转发给 MediaSession）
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
    void slot_memberListContextMenu(const QPoint& pos);
    void slot_kickAction();
    void slot_muteAction();

private:
    void initMeetingLayout();
    void updateScreenLayout();
    void switchToGalleryMode();
    void switchToMainViewMode();
    void addCardToLayout(QWidget* card);
    void removeCardFromLayout(QWidget* card);
    CameraCard createCameraCard(const QString& title, bool mirror);
    void createLocalCard();
    void destroyLocalCard();
    void removeAllRemoteCards();
    void resetControlButtons();

    Ui::MeetingDialog* ui = nullptr;
    QTimer* m_timer = nullptr;
    QTimer* m_recordTimer = nullptr;
    int m_elapsedSec = 0;
    int m_recordSec = 0;

    int m_meetingId = 0;
    bool m_isCreator = false;
    int m_selectedMemberId = 0;
    std::map<int, QListWidgetItem*> m_memberItems;
    std::map<int, bool> m_memberIsCreator;
    std::set<int> m_mutedUsers;

    // 视频渲染布局（纯 UI 控件）
    Renderer* m_mainRenderer = nullptr;
    QHBoxLayout* m_videoAreaLayout = nullptr;
    QWidget* m_screenContainer = nullptr;
    QScrollArea* m_cameraScroll = nullptr;
    QWidget* m_cardContainer = nullptr;
    QVBoxLayout* m_cardLayout = nullptr;
    QWidget* m_galleryContainer = nullptr;
    QGridLayout* m_galleryLayout = nullptr;
    bool m_galleryMode = false;

    CameraCard m_localCard;
    std::map<int, CameraCard> m_remoteCards;

    // Mac 适配卡片尺寸：168px 侧列宽，卡片 152×136（152×114 严格 4:3 视频 + 22px 名称栏）
    static constexpr int CAMERA_STRIP_WIDTH = 168;
    static constexpr int LOCAL_CARD_WIDTH   = 152;
    static constexpr int LOCAL_CARD_HEIGHT  = 136;

    // UI 按钮状态
    bool m_cameraOn = false;
    bool m_screenOn = false;
    bool m_hasRemoteScreen = false;
    QString m_remoteScreenSharerName;
    bool m_selfMuted = true;
    bool m_mutedByHost = false;
    bool m_recording = false;

protected:
    void closeEvent(QCloseEvent* event) override;
};

#endif // MEETINGDIALOG_H
