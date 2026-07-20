#pragma once
#include<cstring>

/*-------------数据库信息-----------------*/
#define _DEF_DB_NAME                ("wechat_db")
#define _DEF_DB_IP                  ("localhost")
#define _DEF_DB_USER                ("root")
#define _DEF_DB_PWD                 ("your_password")
/*--------------------------------------*/

//缓冲区大小
#define _DEF_BUFFER_SIZE            (4096)
//epoll最大长度
#define _DEF_EPOLL_SIZE             (4096)
//线程池阈值
#define _DEF_THREAD_MAX             (32)
#define _DEF_THREAD_MIN             (4)
#define _DEF_QUEUE_MAX              (256)
//IP地址长度
#define _DEF_IP_SIZE                (16)

//加载库的版本号
#define _DEF_VERSION_LOW            (2)
#define _DEF_VERSION_HIGH           (2)
//服务器IP
#define _DEF_SERVER_IP              ("172.20.10.13")
//服务器端口号
#define _DEF_TCP_PORT            (8080)
//UDP 媒体中继端口
#define _DEF_UDP_PORT         (8081)
//TCP协议监听队列的最大长度
#define _DEF_TCP_LISTEN_MAX         (128)

//手机号, 昵称, 密码的最大长度
#define _DEF_MAX_LENGTH             (30)
//个性签名最大长度
#define _DEF_FEELING_LENGTH         (100)
//聊天最大长度
#define _DEF_CONTENT_LENGTH         (1024 * 8)
//注册回复
#define _DEF_REGISTER_SUCCESS       (0)
#define _DEF_NAME_EXIST             (1)
#define _DEF_TEL_EXIST              (2)
//登录回复
#define _DEF_LOGIN_SUCCESS          (0)
#define _DEF_TEL_NOT_EXISTS         (1)
#define _DEF_PASSWORD_ERROR         (2)
//添加好友回复
#define _DEF_FRIEND_NOT_EXISTS      (0)
#define _DEF_CANNOT_ADD_SELF        (1)  //不能添加自己
#define _DEF_ALREADY_FRIEND         (2)
#define _DEF_REQUEST_ALREADY_SEND   (3)  //已经发送过请求，请勿重复
#define _DEF_REQUEST_SEND           (4)  //请求已发送，等待对方确认
#define _DEF_ADD_FRIEND_SUCCESS     (5)
#define _DEF_REQUEST_REFUSE         (6)  //对方拒绝了你的好友请求

//在线状态
#define _DEF_STATUS_OFFLINE         (0)
#define _DEF_STATUS_ONLINE          (1)
#define _DEF_STATUS_SHADOW          (2)

//声明一个结构体类型的变量
typedef int packType;

//声明结构体类型的宏
#define _DEF_PROTOCOL_BASE          (1000)
//注册请求
#define _DEF_REGISTER_RQ            (_DEF_PROTOCOL_BASE + 1)
//注册回复
#define _DEF_REGISTER_RS            (_DEF_PROTOCOL_BASE + 2)
//登录请求
#define _DEF_LOGIN_RQ               (_DEF_PROTOCOL_BASE + 3)
//登录回复
#define _DEF_LOGIN_RS               (_DEF_PROTOCOL_BASE + 4)
//添加好友请求
#define _DEF_ADD_FRIEND_RQ          (_DEF_PROTOCOL_BASE + 5)
//添加好友回复
#define _DEF_ADD_FRIEND_RS          (_DEF_PROTOCOL_BASE + 6)
//私聊请求
#define _DEF_USER_CHAT_RQ           (_DEF_PROTOCOL_BASE + 7)
//私聊通知
#define _DEF_USER_CHAT_NOTIFY       (_DEF_PROTOCOL_BASE + 8)
//用户信息
#define _DEF_FRIEND_INFO            (_DEF_PROTOCOL_BASE + 10)
//好友请求通知
#define _DEF_FRIEND_REQUEST_NOTIFY  (_DEF_PROTOCOL_BASE + 11)
//创建会议请求
#define _DEF_MEETING_CREATE_RQ      (_DEF_PROTOCOL_BASE + 12)
//创建会议回复
#define _DEF_MEETING_CREATE_RS      (_DEF_PROTOCOL_BASE + 13)
//加入会议请求
#define _DEF_MEETING_JOIN_RQ        (_DEF_PROTOCOL_BASE + 14)
//加入会议回复
#define _DEF_MEETING_JOIN_RS        (_DEF_PROTOCOL_BASE + 15)
//退出会议请求
#define _DEF_MEETING_EXIT_RQ        (_DEF_PROTOCOL_BASE + 16)
//新成员加入通知
#define _DEF_MEETING_JOIN_NOTIFY    (_DEF_PROTOCOL_BASE + 17)
//成员退出通知
#define _DEF_MEETING_EXIT_NOTIFY    (_DEF_PROTOCOL_BASE + 18)
//会议聊天请求
#define _DEF_MEETING_CHAT_RQ        (_DEF_PROTOCOL_BASE + 19)
//会议聊天广播
#define _DEF_MEETING_CHAT_NOTIFY    (_DEF_PROTOCOL_BASE + 20)
//会议成员信息
#define _DEF_MEETING_MEMBER_INFO    (_DEF_PROTOCOL_BASE + 21)
//结束会议请求（仅主持人）
#define _DEF_MEETING_END_RQ         (_DEF_PROTOCOL_BASE + 27)
//好友请求列表
#define _DEF_GET_FRIEND_REQUESTS_RQ  (_DEF_PROTOCOL_BASE + 30)
#define _DEF_GET_FRIEND_REQUESTS_RS  (_DEF_PROTOCOL_BASE + 31)
//好友请求操作（同意/拒绝）
#define _DEF_FRIEND_REQUEST_ACTION_RQ (_DEF_PROTOCOL_BASE + 32)
#define _DEF_FRIEND_REQUEST_ACTION_RS (_DEF_PROTOCOL_BASE + 33)
//踢人请求
#define _DEF_MEETING_KICK_RQ        (_DEF_PROTOCOL_BASE + 28)
//踢人通知
#define _DEF_MEETING_KICK_NOTIFY    (_DEF_PROTOCOL_BASE + 29)
//禁言请求
#define _DEF_MEETING_MUTE_RQ        (_DEF_PROTOCOL_BASE + 34)
//禁言通知
#define _DEF_MEETING_MUTE_NOTIFY    (_DEF_PROTOCOL_BASE + 35)
//被其他登录踢下线通知
#define _DEF_FORCE_LOGOUT_NOTIFY    (_DEF_PROTOCOL_BASE + 36)
//IDR 关键帧请求（新加入者 → 已有成员，要求立即发送 I 帧）
#define _DEF_MEETING_IDR_REQUEST    (_DEF_PROTOCOL_BASE + 37)
//NACK 丢包重传请求（接收端 → 发送端，要求重发丢失的 RTP 包）
#define _DEF_MEETING_NACK_RQ        (_DEF_PROTOCOL_BASE + 38)
//订阅请求（客户端 → 服务端，声明要收哪些用户的流）
#define _DEF_MEETING_SUBSCRIBE_RQ   (_DEF_PROTOCOL_BASE + 39)
//心跳协议
#define _DEF_HEARTBEAT_PING          (_DEF_PROTOCOL_BASE + 40)
#define _DEF_HEARTBEAT_PONG          (_DEF_PROTOCOL_BASE + 41)
//ASR 语音识别控制请求（主持人 → 服务端）
#define _DEF_MEETING_ASR_CONTROL    (_DEF_PROTOCOL_BASE + 42)
//ASR 语音识别状态通知（服务端 → 全员广播）
#define _DEF_MEETING_ASR_NOTIFY     (_DEF_PROTOCOL_BASE + 43)
//结构体宏的个数
#define _DEF_PROTOCOL_COUNT         (46)

//结构体声明
//注册请求
typedef struct _STRU_REGISTER_RQ {
    packType type;
    char name[_DEF_MAX_LENGTH];
    char tel[_DEF_MAX_LENGTH];
    char pass[_DEF_MAX_LENGTH];
    _STRU_REGISTER_RQ() : type(_DEF_REGISTER_RQ) {
        memset(name, 0, _DEF_MAX_LENGTH);
        memset(tel, 0, _DEF_MAX_LENGTH);
        memset(pass, 0, _DEF_MAX_LENGTH);
    }
}_STRU_REGISTER_RQ;
//注册回复
typedef struct _STRU_REGISTER_RS {
    packType type;
    int result;
    _STRU_REGISTER_RS() : type(_DEF_REGISTER_RS), result(_DEF_NAME_EXIST) {
    }
}_STRU_REGISTER_RS;
//登录请求
typedef struct _STRU_LOGIN_RQ {
    packType type;
    char tel[_DEF_MAX_LENGTH];
    char pass[_DEF_MAX_LENGTH];
    _STRU_LOGIN_RQ() : type(_DEF_LOGIN_RQ) {
        memset(tel, 0, _DEF_MAX_LENGTH);
        memset(pass, 0, _DEF_MAX_LENGTH);
    }
}_STRU_LOGIN_RQ;
//登录回复
typedef struct _STRU_LOGIN_RS {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int result;
    _STRU_LOGIN_RS() : type(_DEF_LOGIN_RS), userId(0), result(_DEF_PASSWORD_ERROR) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_LOGIN_RS;
//添加好友请求
typedef struct _STRU_ADD_FRIEND_RQ {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    char friendName[_DEF_MAX_LENGTH];
    _STRU_ADD_FRIEND_RQ() : type(_DEF_ADD_FRIEND_RQ), userId(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
        memset(friendName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_ADD_FRIEND_RQ;
//添加好友回复
typedef struct _STRU_ADD_FRIEND_RS {
    packType type;
    int result;
    int requestId; //请求记录在数据库中的ID（同意/拒绝回传）
    _STRU_ADD_FRIEND_RS() : type(_DEF_ADD_FRIEND_RS), result(_DEF_FRIEND_NOT_EXISTS), requestId(0) {

    }
}_STRU_ADD_FRIEND_RS;
//私聊请求
typedef struct _STRU_USER_CHAT_RQ {
    packType type;
    int senderId;
    int receiverId;
    char content[_DEF_CONTENT_LENGTH];
    _STRU_USER_CHAT_RQ() : type(_DEF_USER_CHAT_RQ), senderId(0), receiverId(0) {
        memset(content, 0, _DEF_CONTENT_LENGTH);
    }
}_STRU_USER_CHAT_RQ;
//私聊通知
typedef struct _STRU_USER_CHAT_NOTIFY {
    packType type;
    int senderId;
    char senderName[_DEF_MAX_LENGTH];
    char content[_DEF_CONTENT_LENGTH];
    _STRU_USER_CHAT_NOTIFY() : type(_DEF_USER_CHAT_NOTIFY), senderId(0) {
        memset(senderName, 0, _DEF_MAX_LENGTH);
        memset(content, 0, _DEF_CONTENT_LENGTH);
    }
}_STRU_USER_CHAT_NOTIFY;
//用户信息
typedef struct _STRU_FRIEND_INFO {
    packType type;
    int id;
    char name[_DEF_MAX_LENGTH];
    int iconId;
    char feeling[_DEF_FEELING_LENGTH];
    int status;
    _STRU_FRIEND_INFO() :type(_DEF_FRIEND_INFO), id(0), iconId(0), status(0) {
        memset(name, 0, _DEF_MAX_LENGTH);
        memset(feeling, 0, _DEF_FEELING_LENGTH);
    }
}_STRU_FRIEND_INFO;

//好友请求通知（服务器 → 目标用户）
typedef struct _STRU_FRIEND_REQUEST_NOTIFY {
    packType type;
    int fromId;
    char fromName[_DEF_MAX_LENGTH];
    int requestId; //请求记录在数据库中的ID（同意/拒绝回传）
    _STRU_FRIEND_REQUEST_NOTIFY(): type(_DEF_FRIEND_REQUEST_NOTIFY), fromId(0), requestId(0) {
        memset(fromName, 0, sizeof(fromName));
    }
} _STRU_FRIEND_REQUEST_NOTIFY;
//创建会议请求
typedef struct _STRU_MEETING_CREATE_RQ {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    unsigned short udpPort;       // 客户端绑定的 UDP 端口
    unsigned int ssrcAudio;       // 音频流 SSRC
    unsigned int ssrcCameraLow;   // 摄像头低层 SSRC
    unsigned int ssrcCameraHigh;  // 摄像头高层 SSRC
    unsigned int ssrcScreenLow;   // 屏幕共享低层 SSRC
    unsigned int ssrcScreenHigh;  // 屏幕共享高层 SSRC
    _STRU_MEETING_CREATE_RQ() : type(_DEF_MEETING_CREATE_RQ), userId(0),
        udpPort(0), ssrcAudio(0), ssrcCameraLow(0), ssrcCameraHigh(0),
        ssrcScreenLow(0), ssrcScreenHigh(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_CREATE_RQ;

typedef struct _STRU_MEETING_CREATE_RS {
    packType type;
    int meetingId;
    int result;
    _STRU_MEETING_CREATE_RS() : type(_DEF_MEETING_CREATE_RS), meetingId(0), result(0) {
    }
}_STRU_MEETING_CREATE_RS;

typedef struct _STRU_MEETING_JOIN_RQ {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int meetingId;
    unsigned short udpPort;       // 客户端绑定的 UDP 端口
    unsigned int ssrcAudio;       // 音频流 SSRC
    unsigned int ssrcCameraLow;   // 摄像头低层 SSRC
    unsigned int ssrcCameraHigh;  // 摄像头高层 SSRC
    unsigned int ssrcScreenLow;   // 屏幕共享低层 SSRC
    unsigned int ssrcScreenHigh;  // 屏幕共享高层 SSRC
    _STRU_MEETING_JOIN_RQ() : type(_DEF_MEETING_JOIN_RQ), userId(0), meetingId(0),
        udpPort(0), ssrcAudio(0), ssrcCameraLow(0), ssrcCameraHigh(0),
        ssrcScreenLow(0), ssrcScreenHigh(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_JOIN_RQ;

typedef struct _STRU_MEETING_JOIN_RS {
    packType type;
    int meetingId;
    int result;
    int isCreator; //服务器告知是否为会议主持人
    _STRU_MEETING_JOIN_RS() : type(_DEF_MEETING_JOIN_RS), meetingId(0), result(0), isCreator(0) {
    }
}_STRU_MEETING_JOIN_RS;

typedef struct _STRU_MEETING_EXIT_RQ {
    packType type;
    int userId;
    int meetingId;
    _STRU_MEETING_EXIT_RQ() : type(_DEF_MEETING_EXIT_RQ), userId(0), meetingId(0) {
    }
}_STRU_MEETING_EXIT_RQ;

typedef struct _STRU_MEETING_JOIN_NOTIFY {
    packType type;
    int meetingId;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int isCreator;  // 新成员是否为会议主持人
    unsigned short udpPort;       // 客户端绑定的 UDP 端口
    unsigned int ssrcAudio;       // 音频流 SSRC
    unsigned int ssrcCameraLow;   // 摄像头低层 SSRC
    unsigned int ssrcCameraHigh;  // 摄像头高层 SSRC
    unsigned int ssrcScreenLow;   // 屏幕共享低层 SSRC
    unsigned int ssrcScreenHigh;  // 屏幕共享高层 SSRC
    _STRU_MEETING_JOIN_NOTIFY() : type(_DEF_MEETING_JOIN_NOTIFY), meetingId(0), userId(0), isCreator(0),
        udpPort(0), ssrcAudio(0), ssrcCameraLow(0), ssrcCameraHigh(0),
        ssrcScreenLow(0), ssrcScreenHigh(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_JOIN_NOTIFY;

typedef struct _STRU_MEETING_EXIT_NOTIFY {
    packType type;
    int meetingId;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int isMeetingEnd; // 1=主持人退出会议结束, 0=仅成员离开
    _STRU_MEETING_EXIT_NOTIFY() : type(_DEF_MEETING_EXIT_NOTIFY), meetingId(0), userId(0), isMeetingEnd(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_EXIT_NOTIFY;

typedef struct _STRU_MEETING_CHAT_RQ {
    packType type;
    int userId;
    int meetingId;
    char content[_DEF_CONTENT_LENGTH];
    _STRU_MEETING_CHAT_RQ() : type(_DEF_MEETING_CHAT_RQ), userId(0), meetingId(0) {
        memset(content, 0, _DEF_CONTENT_LENGTH);
    }
}_STRU_MEETING_CHAT_RQ;

typedef struct _STRU_MEETING_CHAT_NOTIFY {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int meetingId;
    char content[_DEF_CONTENT_LENGTH];
    _STRU_MEETING_CHAT_NOTIFY() : type(_DEF_MEETING_CHAT_NOTIFY), userId(0), meetingId(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
        memset(content, 0, _DEF_CONTENT_LENGTH);
    }
}_STRU_MEETING_CHAT_NOTIFY;

typedef struct _STRU_MEETING_MEMBER_INFO {
    packType type;
    int meetingId;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int isCreator;  // 是否为会议主持人
    unsigned short udpPort;       // 客户端绑定的 UDP 端口
    unsigned int ssrcAudio;       // 音频流 SSRC
    unsigned int ssrcCameraLow;   // 摄像头低层 SSRC
    unsigned int ssrcCameraHigh;  // 摄像头高层 SSRC
    unsigned int ssrcScreenLow;   // 屏幕共享低层 SSRC
    unsigned int ssrcScreenHigh;  // 屏幕共享高层 SSRC
    _STRU_MEETING_MEMBER_INFO() : type(_DEF_MEETING_MEMBER_INFO), meetingId(0), userId(0), isCreator(0),
        udpPort(0), ssrcAudio(0), ssrcCameraLow(0), ssrcCameraHigh(0),
        ssrcScreenLow(0), ssrcScreenHigh(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_MEMBER_INFO;

// 踢人请求（主持人 → 服务端）
typedef struct _STRU_MEETING_KICK_RQ {
    packType type;
    int userId;         // 操作者（主持人）
    int meetingId;
    int targetUserId;   // 被踢者
    _STRU_MEETING_KICK_RQ() : type(_DEF_MEETING_KICK_RQ), userId(0), meetingId(0), targetUserId(0) {
    }
}_STRU_MEETING_KICK_RQ;

// 踢人通知（服务端 → 被踢者，点对点）
typedef struct _STRU_MEETING_KICK_NOTIFY {
    packType type;
    int meetingId;
    _STRU_MEETING_KICK_NOTIFY() : type(_DEF_MEETING_KICK_NOTIFY), meetingId(0) {
    }
}_STRU_MEETING_KICK_NOTIFY;

// 禁言请求（主持人 → 服务端）
typedef struct _STRU_MEETING_MUTE_RQ {
    packType type;
    int userId;         // 操作者（主持人）
    int meetingId;
    int targetUserId;   // 被禁言者
    int isMuted;        // 1=禁言, 0=解除禁言
    _STRU_MEETING_MUTE_RQ() : type(_DEF_MEETING_MUTE_RQ), userId(0), meetingId(0), targetUserId(0), isMuted(0) {
    }
}_STRU_MEETING_MUTE_RQ;

// 禁言通知（服务端 → 被禁言者 + 广播全员）
typedef struct _STRU_MEETING_MUTE_NOTIFY {
    packType type;
    int meetingId;
    int userId;         // 被禁言者
    int isMuted;        // 1=禁言, 0=解除
    _STRU_MEETING_MUTE_NOTIFY() : type(_DEF_MEETING_MUTE_NOTIFY), meetingId(0), userId(0), isMuted(0) {
    }
}_STRU_MEETING_MUTE_NOTIFY;

// --- 音频协议 ---
#define _DEF_MEETING_AUDIO_RQ        (_DEF_PROTOCOL_BASE + 22)

typedef struct _STRU_MEETING_AUDIO_RQ {
    packType type;
    int userId;
    int meetingId;
    int dataLen;
    char data[4096];  // Opus 编码帧最大约 1275B，4096 留足安全余量
    _STRU_MEETING_AUDIO_RQ() : type(_DEF_MEETING_AUDIO_RQ), userId(0),
                               meetingId(0), dataLen(0) {
        memset(data, 0, sizeof(data));
    }
}_STRU_MEETING_AUDIO_RQ;

// --- 视频协议 ---
#define _DEF_MEETING_VIDEO_RQ        (_DEF_PROTOCOL_BASE + 23)

// --- 删除好友协议 ---
#define _DEF_DELETE_FRIEND_RQ        (_DEF_PROTOCOL_BASE + 24)
#define _DEF_DELETE_FRIEND_RS        (_DEF_PROTOCOL_BASE + 25)

// --- 好友状态推送协议 ---
#define _DEF_FRIEND_STATUS_NOTIFY    (_DEF_PROTOCOL_BASE + 26)

// 视频流类型：确保双流收发端对轨道标识达成一致
enum VideoStreamType {
    STREAM_CAMERA = 0,  // 主流：摄像头
    STREAM_SCREEN = 1   // 辅流：屏幕共享
};

typedef struct _STRU_MEETING_VIDEO_RQ {
    packType type;
    int userId;
    int meetingId;
    int dataLen;
    int codec;       // 0=JPEG, 1=H.264
    int videoSource;  // 0=摄像头, 1=屏幕共享
    char data[524288];  // 512KB 缓冲：1920×1080@12Mbps 的 I 帧可达 200-400KB
    _STRU_MEETING_VIDEO_RQ() : type(_DEF_MEETING_VIDEO_RQ), userId(0),
                               meetingId(0), dataLen(0), codec(0), videoSource(0) {
        memset(data, 0, sizeof(data));
    }
}_STRU_MEETING_VIDEO_RQ;

//删除好友请求
typedef struct _STRU_DELETE_FRIEND_RQ {
    packType type;
    int userId;
    int friendId;
    _STRU_DELETE_FRIEND_RQ() : type(_DEF_DELETE_FRIEND_RQ), userId(0), friendId(0) {
    }
}_STRU_DELETE_FRIEND_RQ;

//删除好友回复
typedef struct _STRU_DELETE_FRIEND_RS {
    packType type;
    int result;     //0=成功, 1=失败
    int friendId;
    _STRU_DELETE_FRIEND_RS() : type(_DEF_DELETE_FRIEND_RS), result(1), friendId(0) {
    }
}_STRU_DELETE_FRIEND_RS;

//好友状态推送通知
typedef struct _STRU_FRIEND_STATUS_NOTIFY {
    packType type;
    int userId;     //状态变更的好友ID
    int status;     //_DEF_STATUS_ONLINE 或 _DEF_STATUS_OFFLINE
    _STRU_FRIEND_STATUS_NOTIFY() : type(_DEF_FRIEND_STATUS_NOTIFY), userId(0), status(0) {
    }
}_STRU_FRIEND_STATUS_NOTIFY;

//获取好友请求列表请求
typedef struct _STRU_GET_FRIEND_REQUESTS_RQ {
    packType type;
    int userId;
    _STRU_GET_FRIEND_REQUESTS_RQ() : type(_DEF_GET_FRIEND_REQUESTS_RQ), userId(0) {
    }
}_STRU_GET_FRIEND_REQUESTS_RQ;

//单条好友请求信息
typedef struct _STRU_FRIEND_REQUEST_ITEM {
    int requestId;
    int fromId;
    char fromName[_DEF_MAX_LENGTH];
    _STRU_FRIEND_REQUEST_ITEM() : requestId(0), fromId(0) {
        memset(fromName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_FRIEND_REQUEST_ITEM;

//获取好友请求列表回复
#define _DEF_MAX_FRIEND_REQUESTS (50)
typedef struct _STRU_GET_FRIEND_REQUESTS_RS {
    packType type;
    int count;
    _STRU_FRIEND_REQUEST_ITEM items[_DEF_MAX_FRIEND_REQUESTS];
    _STRU_GET_FRIEND_REQUESTS_RS() : type(_DEF_GET_FRIEND_REQUESTS_RS), count(0) {
        memset(items, 0, sizeof(items));
    }
}_STRU_GET_FRIEND_REQUESTS_RS;

//好友请求操作（同意/拒绝）
#define _DEF_REQUEST_ACCEPT          (1)
#define _DEF_REQUEST_REFUSE_ACTION   (2)
typedef struct _STRU_FRIEND_REQUEST_ACTION_RQ {
    packType type;
    int userId;
    int requestId;
    int action; // _DEF_REQUEST_ACCEPT 或 _DEF_REQUEST_REFUSE_ACTION
    char friendName[_DEF_MAX_LENGTH];
    _STRU_FRIEND_REQUEST_ACTION_RQ() : type(_DEF_FRIEND_REQUEST_ACTION_RQ),
                                       userId(0), requestId(0), action(0) {
        memset(friendName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_FRIEND_REQUEST_ACTION_RQ;

//好友请求操作回复
typedef struct _STRU_FRIEND_REQUEST_ACTION_RS {
    packType type;
    int requestId;
    int result; //0=成功, 1=失败
    int action; //同意或拒绝
    _STRU_FRIEND_REQUEST_ACTION_RS() : type(_DEF_FRIEND_REQUEST_ACTION_RS),
                                       requestId(0), result(1), action(0) {
    }
}_STRU_FRIEND_REQUEST_ACTION_RS;

//IDR 关键帧请求：新加入者 → 服务端 → 已有成员
typedef struct _STRU_MEETING_IDR_REQUEST {
    packType type;          // _DEF_MEETING_IDR_REQUEST (1037)
    int meetingId;          // 会议号
    int targetUserId;       // 应向谁请求 IDR（已有成员的 userId）
    int videoSource;        // 0=摄像头(STREAM_CAMERA), 1=屏幕共享(STREAM_SCREEN)
    _STRU_MEETING_IDR_REQUEST() : type(_DEF_MEETING_IDR_REQUEST),
                                   meetingId(0), targetUserId(0), videoSource(0) {}
}_STRU_MEETING_IDR_REQUEST;

//NACK 丢包重传请求：接收端 → 服务端 → 发送端
typedef struct _STRU_MEETING_NACK_RQ {
    packType type;            // _DEF_MEETING_NACK_RQ (1038)
    int meetingId;            // 会议号
    unsigned int ssrc;        // 丢失包的 SSRC
    unsigned short firstLostSeq;  // 第一个丢失的序列号
    unsigned short count;     // 连续丢失数量
    _STRU_MEETING_NACK_RQ() : type(_DEF_MEETING_NACK_RQ),
                               meetingId(0), ssrc(0), firstLostSeq(0), count(0) {}
}_STRU_MEETING_NACK_RQ;

//订阅请求：客户端 → 服务端，声明要收哪些发布者的流
#define _DEF_MAX_SUBSCRIBE_TARGETS  (10)
typedef struct _STRU_MEETING_SUBSCRIBE_RQ {
    packType type;          // _DEF_MEETING_SUBSCRIBE_RQ (1039)
    int userId;             // 订阅者（谁发起订阅）
    int meetingId;
    int count;              // publisherIds 有效个数，0 表示取消全部订阅
    int publisherIds[_DEF_MAX_SUBSCRIBE_TARGETS];  // 要订阅的发布者 userId 列表
    _STRU_MEETING_SUBSCRIBE_RQ() : type(_DEF_MEETING_SUBSCRIBE_RQ),
        userId(0), meetingId(0), count(0) {
        memset(publisherIds, 0, sizeof(publisherIds));
    }
}_STRU_MEETING_SUBSCRIBE_RQ;

typedef struct _STRU_HEARTBEAT_PING {
    packType type;
    int userId;
    int meetingId;
    _STRU_HEARTBEAT_PING() : type(_DEF_HEARTBEAT_PING), userId(0), meetingId(0) {}
} _STRU_HEARTBEAT_PING;

typedef struct _STRU_HEARTBEAT_PONG {
    packType type;
    int userId;
    int meetingId;
    _STRU_HEARTBEAT_PONG() : type(_DEF_HEARTBEAT_PONG), userId(0), meetingId(0) {}
} _STRU_HEARTBEAT_PONG;

// ASR 控制操作
#define _DEF_ASR_ACTION_START       (1)
#define _DEF_ASR_ACTION_STOP        (0)

// ASR 控制请求（主持人 → 服务端）
typedef struct _STRU_MEETING_ASR_CONTROL {
    packType type;
    int userId;
    int meetingId;
    int action;         // 1=START, 0=STOP
    _STRU_MEETING_ASR_CONTROL() : type(_DEF_MEETING_ASR_CONTROL),
        userId(0), meetingId(0), action(0) {
    }
}_STRU_MEETING_ASR_CONTROL;

// ASR 状态通知（服务端 → 全员广播）
typedef struct _STRU_MEETING_ASR_NOTIFY {
    packType type;
    int meetingId;
    int userId;         // 发起者（主持人）
    int action;         // 1=START, 0=STOP
    _STRU_MEETING_ASR_NOTIFY() : type(_DEF_MEETING_ASR_NOTIFY),
        meetingId(0), userId(0), action(0) {
    }
}_STRU_MEETING_ASR_NOTIFY;
