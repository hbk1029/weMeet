#ifndef KERNEL_H
#define KERNEL_H
#include"login_dialog.h"
#include"friend_list.h"
#include"friend_item.h"
#include"./network/def.h"
#include"./network/tcp_mediator.h"
#include"./network/udp_mediator.h"
#include"./network/rtcp_manager.h"
#include"./network/rtp_retrans.h"
#include<memory>
#include<QObject>
#include<QTimer>
#include<QMap>
#include<QHash>
#include<QSet>
#include"meeting_dialog.h"
#include"chat_dialog.h"

class Kernel;
typedef void (Kernel::*ProtocolHandler)(const char* data, int len);

class Kernel : public QObject
{
    Q_OBJECT
public:
    explicit Kernel(QObject *parent = nullptr);
    static Kernel* getSingleInstance();

    // QSettings 账户凭据存储（静态工具方法，Kernel 和 FriendList 共用）
    static void saveAccount(const QString& tel, const QString& pass);
    static QString loadAccount(const QString& tel);
    static QStringList listAccounts();
#ifdef FEATURE_TEST_AUTOMATION
    void setAutomationMode(bool enabled) { m_automationMode = enabled; }
    void setAutomationSyntheticMode(bool enabled) { m_automationSyntheticMode = enabled; }
    MeetingDialog* automationMeetingDialog() const { return m_pMeetingDlg; }
    int automationMeetingId() const { return m_currentMeetingId; }
    void automationDisconnectTcp();
#endif
#ifdef FEATURE_RTC_TEST_TELEMETRY
    quint32 automationAudioSsrc() const { return m_ssrcAudio; }
    quint32 automationCameraLowSsrc() const { return m_ssrcCameraLow; }
    quint32 automationCameraHighSsrc() const { return m_ssrcCameraHigh; }
    quint32 automationScreenLowSsrc() const { return m_ssrcScreenLow; }
    quint32 automationScreenHighSsrc() const { return m_ssrcScreenHigh; }
    void automationResetFirstRtp(quint32 ssrc);
#endif
    //初始化数组
    void setProtocol();
    //处理注册回复
    void dealRegisterRs(const char* data, int len);
    //处理登录回复
    void dealLoginRs(const char* data, int len);
    //处理用户信息
    void dealFriendInfo(const char* data, int len);
    //处理添加好友回复
    void dealAddFriendRs(const char* data, int len);
    //处理好友请求通知
    void dealFriendRequestNotify(const char* data, int len);
    //处理视频空帧信令（停止显示远端视频流，仅通过 TCP 发送）
    void dealMeetingVideoNotify(const char* data, int len);
    //处理创建会议回复
    void dealMeetingCreateRs(const char* data, int len);
    //处理加入会议回复
    void dealMeetingJoinRs(const char* data, int len);
    //处理新成员加入通知
    void dealMeetingJoinNotify(const char* data, int len);
    //处理成员退出通知
    void dealMeetingExitNotify(const char* data, int len);
    //处理会议聊天通知
    void dealMeetingChatNotify(const char* data, int len);
    //处理私聊通知
    void dealUserChatNotify(const char* data, int len);
    //处理会议成员信息
    void dealMeetingMemberInfo(const char* data, int len);
    //处理被踢通知
    void dealMeetingKickNotify(const char* data, int len);
    //处理禁言通知
    void dealMeetingMuteNotify(const char* data, int len);
    //处理被其他登录踢下线通知
    void dealForceLogoutNotify(const char* data, int len);
    //处理删除好友回复
    void dealDeleteFriendRs(const char* data, int len);
    //处理好友状态推送
    void dealFriendStatusNotify(const char* data, int len);
    //处理获取好友请求列表回复
    void dealGetFriendRequestsRs(const char* data, int len);
    //处理好友请求操作回复
    void dealFriendRequestActionRs(const char* data, int len);
signals:
    void sig_showMeetingDialog(int meetingId, bool isCreator);
    void sig_friendRequestCountChanged(int count);
#ifdef FEATURE_TEST_AUTOMATION
    void sig_automationLoginResult(bool success, int userId, QString reason);
    void sig_automationFailure(QString stage, QString reason);
    void sig_automationMeetingEnded();
#endif
#ifdef FEATURE_RTC_TEST_TELEMETRY
    void sig_rtcRemoteStreamRegistered(quint32 ssrc, QString streamType, int remoteUserId);
    void sig_rtcFirstRtpSent(quint32 ssrc, QString streamType);
    void sig_rtcFirstRtpReceived(quint32 ssrc, QString streamType, int remoteUserId);
    void sig_rtcReconnectEvent(QString state, int attempt, QString reason);
#endif
private:
    std::unique_ptr<TcpMediator> m_pTcpMediator;
    std::unique_ptr<UdpMediator> m_pUdpMediator;  // RTP 媒体传输

    //RTCP自适应码率
    std::unique_ptr<RtcpManager> m_pRtcpManager;
    QTimer* m_pRtcpTimer;
    std::unique_ptr<RtpRetrans> m_pRtpRetrans;  // NACK 丢包重传
    //本地SSRC（加入会议时随机生成）
    unsigned int m_ssrcAudio;
    unsigned int m_ssrcCameraLow;
    unsigned int m_ssrcCameraHigh;
    unsigned int m_ssrcScreenLow;
    unsigned int m_ssrcScreenHigh;
    unsigned int m_remoteScreenSsrc = 0;  // 远端屏幕共享 SSRC（用于 IDR 请求时判断 videoSource）
    //本地UDP端口（bind后由OS分配）
    unsigned short m_udpLocalPort;

    //音视频同步：会话级统一时钟（入会时启动，elapsed() 为采集时间基准 ms）
    QElapsedTimer m_sessionClock;
    bool m_sessionClockStarted = false;
    void startSessionClock();

    // 远端 SSRC → userId 映射（用于退出时清理）
    std::map<unsigned int, int> m_ssrcToUserId;

    LoginDialog* m_pLoginDlg;
    FriendList* m_pFriendList;
    ProtocolHandler m_protocol[_DEF_PROTOCOL_COUNT];
    std::map<int, FriendItem*> m_mapIdToFriendItem;
    int m_myId;
    QString m_name;
    QString m_myTel;              // 当前登录手机号（切换账号时保存用）
    MeetingDialog* m_pMeetingDlg;
    QMap<int, ChatDialog*> m_userChatDlgs;  // 私聊窗口管理 key=friendId
    int m_currentMeetingId;
    QList<_STRU_FRIEND_REQUEST_ITEM> m_pendingRequests; //待处理好友请求列表

    QString m_serverIP;  // 从 server.conf 读取的服务端 IP
    unsigned short m_serverTcpPort = 0;  // 从 server.conf 读取的 TCP 端口
    unsigned short m_serverUdpPort = 0;  // 从 server.conf 读取的 UDP 端口

    // 可重置计数器（避免 static 导致启停后状态残留）
    int m_dispCount      = 0;  // slot_dealData 分派计数
    int m_rtcpTickCount = 0;  // RTCP 定时器计数
    int m_cameraRecvCount = 0;  // dealMeetingVideoNotify 空帧信令计数
    int m_cameraSkipCount = 0;  // dealMeetingVideoNotify 非空帧丢弃计数
    unsigned short m_audioSeq = 0;   // RTP 音频序列号（跨会议重置）
    unsigned short m_cameraSeqLow = 0;   // RTP 摄像头低层序列号
    unsigned short m_cameraSeqHigh = 0;  // RTP 摄像头高层序列号
    unsigned short m_screenSeqLow = 0;   // RTP 屏幕共享低层序列号
    unsigned short m_screenSeqHigh = 0;  // RTP 屏幕共享高层序列号

    // 心跳
    QTimer* m_pHeartbeatTimer = nullptr;
    int m_heartbeatMissCount = 0;
    bool m_tcpDisconnected = false;
    bool m_clearingMeeting = false;  // cleanupLocalMeeting 重入守卫
    int m_reconnectAttempt = 0;      // 重连尝试次数（指数退避用）
    QTimer* m_pReconnectTimer = nullptr;  // 重连定时器
    bool m_reconnecting = false;     // slot_tcpDisconnected 重入守卫
#ifdef FEATURE_TEST_AUTOMATION
    bool m_automationMode = false;
    bool m_automationSyntheticMode = false;
#endif
#ifdef FEATURE_RTC_TEST_TELEMETRY
    QSet<quint32> m_rtcFirstSentSsrcs;
    QSet<quint32> m_rtcFirstReceivedSsrcs;
    QSet<quint32> m_rtcRegisteredRemoteSsrcs;
    QHash<quint32, QString> m_rtcRemoteStreamTypes;
    QHash<quint32, int> m_rtcRemoteUserIds;
    bool m_rtcReconnectJoinPending = false;
    int m_rtcReconnectJoinAttempt = 0;
#endif

    void resetLogCounters();  // 入会时调用：重置所有日志计数器
    void cleanLogout();  // 登出公共清理：关窗口/清数据/重建网络
    void cleanupLocalMeeting();   // 统一清理本地会议状态
    void cleanupRemoteMember(int userId);  // 清理远端成员的 SSRC 流
    unsigned int generateSsrc();  // 生成 30 位随机 SSRC
    void initRtcp();       // 入会后启动 RTCP
    void uninitRtcp();           // 退出/结束会议时清理 RTCP
    void ensureUdpReady();
    void sendJoinMeetingRequest(int meetingCode);
    bool sendRtpPacket(const QByteArray& data, unsigned char pt,
                       unsigned short& seq, unsigned int ts, unsigned int ssrc);
#ifdef FEATURE_RTC_TEST_TELEMETRY
    QString rtcLocalStreamType(quint32 ssrc) const;
    void rtcRegisterRemoteStream(quint32 ssrc, const QString& streamType, int remoteUserId);
    void rtcObserveFirstReceived(quint32 ssrc);
#endif
#ifdef FEATURE_UDP_PROBE
    void sendUdpProbe();
#endif
    void registerRemoteSsrc(unsigned int ssrcAudio, unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh, unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh, unsigned int userId, const QString& userName);
    void sendSubscribeRequest(int meetingId, const QVector<int>& publisherIds);  // 订阅请求
    void dealMeetingIdrRequest(const char* data, int len);  // IDR 关键帧请求处理
    void dealMeetingNackRq(const char* data, int len);     // NACK 丢包重传处理
    void dealHeartbeatPong(const char* data, int len);      // 心跳 PONG 处理


public slots:
    void slot_closeProcess();
    void slot_dealData(const char* data, int len);
    void slot_registerData(QString name, QString tel, QString pass);
    void slot_loginData(QString tel, QString pass);
    void slot_addFriendItem();
    void slot_meetingCreate();
    void slot_meetingJoin();
    void slot_meetingJoinHistory(QString meetingId);
    void slot_meetingExit();
    void slot_meetingEnd();
    void slot_meetingChat(QString content);
    void slot_openChat(int friendId, const QString& friendName);     // 打开私聊窗口
    void slot_sendUserChat(int friendId, const QString& content);    // 发送私聊消息
    void slot_meetingAudio(QByteArray data, qint64 captureMs);
    void slot_meetingVideo(QByteArray data, int videoSource, int layer, qint64 captureMs);
    void slot_deleteFriend(int friendId);
    void slot_showFriendRequests();
    void slot_acceptFriendRequest(int requestId, int fromId, const QString& fromName);
    void slot_refuseFriendRequest(int requestId);
    void slot_fetchPendingRequests();
    void slot_logout();                           // 退出登录 → 回到登录界面
    void slot_switchAccount(QString tel);          // 切换账号 → 快速登录
    void slot_kickMember(int meetingId, int targetUserId);    // 踢人
    void slot_muteMember(int meetingId, int targetUserId, int isMuted); // 禁言/解除
    void slot_rtcpTick();  // RTCP 定时发送 SR/RR + 自适应码率检查
    void slot_tcpDisconnected();  // TCP 意外断线 → 自动重连
    void slot_sendHeartbeat();    // 定时发送心跳 PING
    void tryReconnect();  // 异步重连（指数退避，无限重试）
};

#endif // KERNEL_H
