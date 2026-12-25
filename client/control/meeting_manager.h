#pragma once
#include "common/protocol.h"
#include <QObject>
#include <QString>
#include <map>
#include <memory>

class QTimer;
class QWidget;
class TcpClient;
class UdpClient;
class RtpSession;
class RtcpManager;
class RtpNack;
class MediaSession;
class FriendList;
class MeetingDialog;

// 会议管理器：负责会议房间、会议窗口、音视频会话（MediaSession）与 UDP/RTP/RTCP/NACK 媒体传输
class MeetingManager : public QObject
{
    Q_OBJECT
public:
    MeetingManager(TcpClient& tcpClient, FriendList& friendList,
                   const QString& serverIp, unsigned short serverUdpPort,
                   QObject* parent = nullptr);
    ~MeetingManager() override;

    // ---- 1. 生命周期与窗口查询（由 Kernel 调用）----
    // 登录成功时调用；若正在会议中断线重连，则自动补发重新入会并返回 true
    bool     onLogin(int userId, const QString& userName);
    void     onLogout();
    void     onTcpDisconnected();
    void     stop();
    QWidget* meetingWindow() const;

    // ---- 2. 处理服务端消息（由 Kernel 分发）----
    // 房间进出
    void handleCreateResult(const char* data, int len);
    void handleJoinResult(const char* data, int len);

    // 成员变更
    void handleMemberInfo(const char* data, int len);
    void handleMemberJoined(const char* data, int len);
    void handleMemberLeft(const char* data, int len);

    // 会内聊天与管控
    void handleChatMessage(const char* data, int len);
    void handleKicked(const char* data, int len);
    void handleMuted(const char* data, int len);

    // 媒体控制信令
    void handleStopVideo(const char* data, int len);
    void handleKeyFrame(const char* data, int len);
    void handleNack(const char* data, int len);

    // 心跳
    void handleHeartbeatPong(const char* data, int len);

signals:
    void sig_heartbeatTimeout();

private slots:
    // UI 业务操作
    void slot_createMeeting();
    void slot_joinMeeting(const QString& meetingId);
    void slot_exitMeeting();
    void slot_endMeeting();
    void slot_sendChat(const QString& content);
    void slot_kickMember(int meetingId, int targetUserId);
    void slot_muteMember(int meetingId, int targetUserId, int isMuted);

    // 媒体输出
    void slot_sendAudio(const QByteArray& data, qint64 captureMs);
    void slot_sendVideo(const QByteArray& data, int videoSource, int layer, qint64 captureMs);

    // 定时任务
    void slot_rtcpTick();
    void slot_sendHeartbeat();

private:
    // 本端 5 路固定 SSRC（音频 + 摄像头低/高 + 屏幕低/高）
    struct LocalSsrcs {
        unsigned int audio      = 0;
        unsigned int cameraLow  = 0;
        unsigned int cameraHigh = 0;
        unsigned int screenLow  = 0;
        unsigned int screenHigh = 0;
    };

    // 远端单路 SSRC 归属
    struct RemoteStream {
        int        userId = 0;
        StreamType type   = STREAM_AUDIO;
    };

    void enterMeeting(int meetingId, bool isCreator);
    void connectMeetingSignals();
    void stopMeetingMedia();
    void clearMeeting();
    void openUdp();
    void openMediaChannel();
    void closeMediaChannel();
    void sendJoinRequest(int meetingCode);
    void sendExitRequest();
    void sendKeyFrameRequest(int targetUserId, int videoSource);
    void addRemoteMember(int userId, const QString& userName,
                         unsigned int ssrcAudio,
                         unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                         unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh);
    void removeRemoteMember(int userId);

    TcpClient&     m_tcpClient;
    FriendList&    m_friendList;
    QString        m_serverIp;
    unsigned short m_serverUdpPort = 0;

    int            m_myId        = 0;
    QString        m_myName;
    int            m_meetingId   = 0;
    bool           m_isRejoining = false;
    bool           m_closing     = false;
    LocalSsrcs     m_localSsrcs;
    std::map<unsigned int, RemoteStream> m_remoteStreams;

    // 定时器（Qt 父子托管，随 MeetingManager 自动释放）
    QTimer*        m_rtcpTimer       = nullptr;
    QTimer*        m_heartbeatTimer  = nullptr;
    int            m_heartbeatMisses = 0;

    // 按依赖顺序声明（逆序析构保证 RtpSession 先于 UdpClient 销毁）
    std::unique_ptr<UdpClient>    m_udpClient;
    std::unique_ptr<RtpSession>    m_rtpSession;
    std::unique_ptr<RtcpManager>  m_rtcpManager;
    std::unique_ptr<RtpNack>   m_rtpNack;
    std::unique_ptr<MediaSession> m_mediaSession;
    MeetingDialog*                m_meetingDlg = nullptr;
};
