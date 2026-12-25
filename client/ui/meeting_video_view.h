#ifndef MEETING_VIDEO_VIEW_H
#define MEETING_VIDEO_VIEW_H

#include <QImage>
#include <QString>
#include <QWidget>
#include <map>

#include "media/video/renderer.h"
#include "media/video/video_frame.h"

class QScrollArea;
class QStackedWidget;
class QVBoxLayout;

// 会议视频展示区：左侧固定屏幕共享区（提示页 ↔ 共享视频），右侧固定参会人卡片竖列（头像占位 ↔ 实时视频）
class MeetingVideoView : public QWidget
{
    Q_OBJECT
public:
    explicit MeetingVideoView(QWidget* parent = nullptr);
    ~MeetingVideoView() override = default;

    void setLocalUserId(int userId);

    // 成员卡片生命周期（入会建占位卡，退会移除卡片）
    void addMemberCard(int userId, const QString& name, bool isCreator);
    void removeMemberCard(int userId);
    void clearRemoteCards();
    void clearAll();

    // 摄像头双态切换（占位头像 ↔ 实时视频，未开摄像头不创建 OpenGL Renderer）
    void startLocalCamera();
    void stopLocalCamera();
    void updateLocalCameraFrame(const QImage& image);
    void updateRemoteCameraFrame(int userId, const YuvFrame& yuv, int width, int height);
    void stopRemoteCamera(int userId);

    // 左侧屏幕共享区
    void setScreenActive(bool active);
    void updateScreenFrame(const YuvFrame& yuv, int width, int height);

private:
    struct MemberCard {
        QWidget*     widget      = nullptr;  // 卡片容器（152x136）
        QVBoxLayout* layout      = nullptr;  // 上：占位或视频（stretch=1），下：姓名条
        QWidget*     placeholder = nullptr;  // 未开摄像头时的居中圆形头像占位
        Renderer*    renderer    = nullptr;  // 开启摄像头时按需创建，关闭后释放
        bool         isLocal     = false;
    };

    MemberCard createMemberCard(const QString& displayName, const QString& avatarText,
                                bool isCreator, bool isLocal);
    void activateVideo(MemberCard& card);
    void deactivateVideo(MemberCard& card);
    void destroyCard(MemberCard& card);

    static constexpr int CARD_STRIP_WIDTH = 168;  // 右侧卡片列固定宽度
    static constexpr int CARD_WIDTH       = 152;  // 单张卡片宽度（画面区 152x114 严格 4:3）
    static constexpr int CARD_HEIGHT      = 136;  // 单张卡片高度（114 画面 + 22 姓名条）
    static constexpr int AVATAR_SIZE      = 44;   // 占位圆形头像直径
    static constexpr int NAME_BAR_HEIGHT  = 22;   // 底部姓名条高度

    QStackedWidget* m_screenStack    = nullptr;
    QWidget*        m_emptyPage      = nullptr;
    Renderer*       m_screenRenderer = nullptr;

    QScrollArea*    m_cardScroll     = nullptr;
    QWidget*        m_cardContainer  = nullptr;
    QVBoxLayout*    m_cardLayout     = nullptr;

    int                        m_localUserId = 0;
    std::map<int, MemberCard>  m_cards;
};

#endif // MEETING_VIDEO_VIEW_H
