#pragma once

#include <cstdint>
#include <cstring>

// =========================================================================
// 版本信息（统一合并，替代原两端重复的 version_info.h）
// =========================================================================
#define WEMEET_STRINGIFY_IMPL(value) #value
#define WEMEET_STRINGIFY(value) WEMEET_STRINGIFY_IMPL(value)

#ifndef WEMEET_GIT_COMMIT
#define WEMEET_GIT_COMMIT unknown
#endif

namespace WeMeetVersion {
static const char* const AppVersion = "0.1.0";
static const char* const GitCommit = WEMEET_STRINGIFY(WEMEET_GIT_COMMIT);
static const char* const BuildTime = __DATE__ " " __TIME__;
static const int ProtocolVersion = 3;
}

// =========================================================================
// 服务端基础常量（数据库默认名 / epoll / 线程池）
// =========================================================================
#define _DEF_DB_NAME                ("wechat_db")
#define _DEF_DB_IP                  ("localhost")
#define _DEF_BUFFER_SIZE            (4096)
#define _DEF_EPOLL_SIZE             (4096)
#define _DEF_THREAD_MAX             (32)
#define _DEF_THREAD_MIN             (4)
#define _DEF_QUEUE_MAX              (256)
#define _DEF_IP_SIZE                (16)
#define _DEF_TCP_LISTEN_MAX         (128)

// =========================================================================
// 通用协议常量与状态码
// =========================================================================
#define _DEF_VERSION_LOW            (2)
#define _DEF_VERSION_HIGH           (2)

#define _DEF_NAME_LENGTH            (30)  // 昵称槽位（与库表 VARCHAR(30) 对齐）
#define _DEF_TEL_LENGTH             (30)  // 手机号槽位（与库表 VARCHAR(30) 对齐）
#define _DEF_PASS_LENGTH            (65)  // 密码槽位（最长 64 字节 + '\0'）
#define _DEF_FEELING_LENGTH         (100)
#define _DEF_CONTENT_LENGTH         (1024 * 8)

// 注册回复
#define _DEF_REGISTER_SUCCESS       (0)
#define _DEF_NAME_EXIST             (1)
#define _DEF_TEL_EXIST              (2)
#define _DEF_REGISTER_INVALID       (3)   // 昵称/手机号/密码格式不合法
#define _DEF_REGISTER_FAILED        (4)   // 服务端内部错误（查库/哈希/写库失败）

// 登录回复
#define _DEF_LOGIN_SUCCESS          (0)
#define _DEF_TEL_NOT_EXISTS         (1)
#define _DEF_PASSWORD_ERROR         (2)

// 创建会议回复
#define _DEF_MEETING_CREATE_SUCCESS (0)
#define _DEF_MEETING_CREATE_FAILED  (1)

// 加入会议回复
#define _DEF_MEETING_JOIN_SUCCESS   (0)
#define _DEF_MEETING_NOT_EXISTS     (1)
#define _DEF_MEETING_ENDED          (2)

// 添加好友回复
#define _DEF_FRIEND_NOT_EXISTS      (0)
#define _DEF_CANNOT_ADD_SELF        (1)
#define _DEF_ALREADY_FRIEND         (2)
#define _DEF_REQUEST_ALREADY_SEND   (3)
#define _DEF_REQUEST_SEND           (4)
#define _DEF_ADD_FRIEND_SUCCESS     (5)
#define _DEF_REQUEST_REFUSE         (6)

// 在线状态
#define _DEF_STATUS_OFFLINE         (0)
#define _DEF_STATUS_ONLINE          (1)
#define _DEF_STATUS_SHADOW          (2)

// 协议包类型
typedef int packType;

// ---- 账号与连接 (1001~1099) ----
#define _DEF_REGISTER_RQ              (1001)
#define _DEF_REGISTER_RS              (1002)
#define _DEF_LOGIN_RQ                 (1003)
#define _DEF_LOGIN_RS                 (1004)
#define _DEF_FORCE_LOGOUT_NOTIFY      (1005)
#define _DEF_HEARTBEAT_PING           (1006)
#define _DEF_HEARTBEAT_PONG           (1007)

// ---- 好友与私聊 (1101~1199) ----
#define _DEF_FRIEND_INFO              (1101)
#define _DEF_FRIEND_STATUS_NOTIFY     (1102)
#define _DEF_ADD_FRIEND_RQ            (1103)
#define _DEF_ADD_FRIEND_RS            (1104)
#define _DEF_FRIEND_REQUEST_NOTIFY    (1105)
#define _DEF_FRIEND_REPLY_RQ          (1106)
#define _DEF_FRIEND_REPLY_RS          (1107)
#define _DEF_DELETE_FRIEND_RQ         (1108)
#define _DEF_DELETE_FRIEND_RS         (1109)
#define _DEF_USER_CHAT_RQ             (1110)
#define _DEF_USER_CHAT_NOTIFY         (1111)

// ---- 会议房间与会控 (1201~1299) ----
#define _DEF_MEETING_CREATE_RQ        (1201)
#define _DEF_MEETING_CREATE_RS        (1202)
#define _DEF_MEETING_JOIN_RQ          (1203)
#define _DEF_MEETING_JOIN_RS          (1204)
#define _DEF_MEETING_JOIN_NOTIFY      (1205)
#define _DEF_MEETING_MEMBER_INFO      (1206)
#define _DEF_MEETING_EXIT_RQ          (1207)
#define _DEF_MEETING_EXIT_NOTIFY      (1208)
#define _DEF_MEETING_END_RQ           (1209)
#define _DEF_MEETING_KICK_RQ          (1210)
#define _DEF_MEETING_KICK_NOTIFY      (1211)
#define _DEF_MEETING_MUTE_RQ          (1212)
#define _DEF_MEETING_MUTE_NOTIFY      (1213)
#define _DEF_MEETING_CHAT_RQ          (1214)
#define _DEF_MEETING_CHAT_NOTIFY      (1215)

// ---- 媒体控制信令 (1301~1399) ----
#define _DEF_MEETING_VIDEO_STOP_RQ     (1301)  // 停止摄像头/屏幕共享请求
#define _DEF_MEETING_VIDEO_STOP_NOTIFY (1302)  // 停止摄像头/屏幕共享广播
#define _DEF_MEETING_IDR_REQUEST       (1303)  // 请求关键帧
#define _DEF_MEETING_NACK_RQ           (1304)  // 请求丢包补发

#define _DEF_PROTOCOL_COUNT            (37)

// 媒体流类型（STREAM_CAMERA=0, STREAM_SCREEN=1 与 TCP 协议 videoSource 一致）
enum StreamType {
    STREAM_CAMERA = 0,  // 摄像头视频流
    STREAM_SCREEN = 1,  // 屏幕共享视频流
    STREAM_AUDIO  = 2   // 音频流
};

#define _DEF_REPLY_ACCEPT           (1)
#define _DEF_REPLY_REFUSE           (2)

// =========================================================================
// 协议结构体（客户端与服务端唯一共享定义，C++14 成员默认初始化）
// =========================================================================

typedef struct _STRU_REGISTER_RQ {
    packType type = _DEF_REGISTER_RQ;
    char name[_DEF_NAME_LENGTH] = {};
    char tel[_DEF_TEL_LENGTH]   = {};
    char pass[_DEF_PASS_LENGTH] = {};
} _STRU_REGISTER_RQ;

typedef struct _STRU_REGISTER_RS {
    packType type = _DEF_REGISTER_RS;
    int result    = _DEF_NAME_EXIST;
} _STRU_REGISTER_RS;

typedef struct _STRU_LOGIN_RQ {
    packType type = _DEF_LOGIN_RQ;
    char tel[_DEF_TEL_LENGTH]   = {};
    char pass[_DEF_PASS_LENGTH] = {};
} _STRU_LOGIN_RQ;

typedef struct _STRU_LOGIN_RS {
    packType type = _DEF_LOGIN_RS;
    int userId    = 0;
    char userName[_DEF_NAME_LENGTH] = {};
    int result    = _DEF_PASSWORD_ERROR;
} _STRU_LOGIN_RS;

typedef struct _STRU_ADD_FRIEND_RQ {
    packType type = _DEF_ADD_FRIEND_RQ;
    char friendName[_DEF_NAME_LENGTH] = {};
} _STRU_ADD_FRIEND_RQ;

typedef struct _STRU_ADD_FRIEND_RS {
    packType type = _DEF_ADD_FRIEND_RS;
    int result    = _DEF_FRIEND_NOT_EXISTS;
    int requestId = 0;
} _STRU_ADD_FRIEND_RS;

typedef struct _STRU_USER_CHAT_RQ {
    packType type  = _DEF_USER_CHAT_RQ;
    int receiverId = 0;
    char content[_DEF_CONTENT_LENGTH] = {};
} _STRU_USER_CHAT_RQ;

typedef struct _STRU_USER_CHAT_NOTIFY {
    packType type = _DEF_USER_CHAT_NOTIFY;
    int senderId  = 0;
    char senderName[_DEF_NAME_LENGTH] = {};
    char content[_DEF_CONTENT_LENGTH] = {};
} _STRU_USER_CHAT_NOTIFY;

typedef struct _STRU_FRIEND_INFO {
    packType type = _DEF_FRIEND_INFO;
    int id        = 0;
    char name[_DEF_NAME_LENGTH]       = {};
    int iconId    = 0;
    char feeling[_DEF_FEELING_LENGTH] = {};
    int status    = 0;
} _STRU_FRIEND_INFO;

typedef struct _STRU_FRIEND_REQUEST_NOTIFY {
    packType type = _DEF_FRIEND_REQUEST_NOTIFY;
    int fromId    = 0;
    char fromName[_DEF_NAME_LENGTH] = {};
    int requestId = 0;
} _STRU_FRIEND_REQUEST_NOTIFY;

typedef struct _STRU_MEETING_CREATE_RQ {
    packType type = _DEF_MEETING_CREATE_RQ;
    unsigned int ssrcAudio       = 0;
    unsigned int ssrcCameraLow   = 0;
    unsigned int ssrcCameraHigh  = 0;
    unsigned int ssrcScreenLow   = 0;
    unsigned int ssrcScreenHigh  = 0;
} _STRU_MEETING_CREATE_RQ;

typedef struct _STRU_MEETING_CREATE_RS {
    packType type = _DEF_MEETING_CREATE_RS;
    int meetingId = 0;
    int result    = 0;
} _STRU_MEETING_CREATE_RS;

typedef struct _STRU_MEETING_JOIN_RQ {
    packType type = _DEF_MEETING_JOIN_RQ;
    int meetingId = 0;
    unsigned int ssrcAudio       = 0;
    unsigned int ssrcCameraLow   = 0;
    unsigned int ssrcCameraHigh  = 0;
    unsigned int ssrcScreenLow   = 0;
    unsigned int ssrcScreenHigh  = 0;
} _STRU_MEETING_JOIN_RQ;

typedef struct _STRU_MEETING_JOIN_RS {
    packType type = _DEF_MEETING_JOIN_RS;
    int meetingId = 0;
    int result    = 0;
    int isCreator = 0;
} _STRU_MEETING_JOIN_RS;

typedef struct _STRU_MEETING_EXIT_RQ {
    packType type = _DEF_MEETING_EXIT_RQ;
    int meetingId = 0;
} _STRU_MEETING_EXIT_RQ;

typedef struct _STRU_MEETING_JOIN_NOTIFY {
    packType type = _DEF_MEETING_JOIN_NOTIFY;
    int meetingId = 0;
    int userId    = 0;
    char userName[_DEF_NAME_LENGTH] = {};
    int isCreator = 0;
    unsigned int ssrcAudio       = 0;
    unsigned int ssrcCameraLow   = 0;
    unsigned int ssrcCameraHigh  = 0;
    unsigned int ssrcScreenLow   = 0;
    unsigned int ssrcScreenHigh  = 0;
} _STRU_MEETING_JOIN_NOTIFY;

typedef struct _STRU_MEETING_EXIT_NOTIFY {
    packType type = _DEF_MEETING_EXIT_NOTIFY;
    int meetingId = 0;
    int userId    = 0;
    char userName[_DEF_NAME_LENGTH] = {};
    int isMeetingEnd = 0;
} _STRU_MEETING_EXIT_NOTIFY;

typedef struct _STRU_MEETING_CHAT_RQ {
    packType type = _DEF_MEETING_CHAT_RQ;
    int meetingId = 0;
    char content[_DEF_CONTENT_LENGTH] = {};
} _STRU_MEETING_CHAT_RQ;

typedef struct _STRU_MEETING_CHAT_NOTIFY {
    packType type = _DEF_MEETING_CHAT_NOTIFY;
    int userId    = 0;
    char userName[_DEF_NAME_LENGTH]   = {};
    int meetingId = 0;
    char content[_DEF_CONTENT_LENGTH] = {};
} _STRU_MEETING_CHAT_NOTIFY;

typedef struct _STRU_MEETING_MEMBER_INFO {
    packType type = _DEF_MEETING_MEMBER_INFO;
    int meetingId = 0;
    int userId    = 0;
    char userName[_DEF_NAME_LENGTH] = {};
    int isCreator = 0;
    unsigned int ssrcAudio       = 0;
    unsigned int ssrcCameraLow   = 0;
    unsigned int ssrcCameraHigh  = 0;
    unsigned int ssrcScreenLow   = 0;
    unsigned int ssrcScreenHigh  = 0;
} _STRU_MEETING_MEMBER_INFO;

typedef struct _STRU_MEETING_KICK_RQ {
    packType type    = _DEF_MEETING_KICK_RQ;
    int meetingId    = 0;
    int targetUserId = 0;
} _STRU_MEETING_KICK_RQ;

typedef struct _STRU_MEETING_KICK_NOTIFY {
    packType type = _DEF_MEETING_KICK_NOTIFY;
    int meetingId = 0;
} _STRU_MEETING_KICK_NOTIFY;

typedef struct _STRU_MEETING_MUTE_RQ {
    packType type    = _DEF_MEETING_MUTE_RQ;
    int meetingId    = 0;
    int targetUserId = 0;
    int isMuted      = 0;
} _STRU_MEETING_MUTE_RQ;

typedef struct _STRU_MEETING_MUTE_NOTIFY {
    packType type = _DEF_MEETING_MUTE_NOTIFY;
    int meetingId = 0;
    int userId    = 0;
    int isMuted   = 0;
} _STRU_MEETING_MUTE_NOTIFY;

typedef struct _STRU_MEETING_VIDEO_STOP_RQ {
    packType type   = _DEF_MEETING_VIDEO_STOP_RQ;
    int meetingId   = 0;
    int videoSource = 0;  // STREAM_CAMERA / STREAM_SCREEN
} _STRU_MEETING_VIDEO_STOP_RQ;

typedef struct _STRU_MEETING_VIDEO_STOP_NOTIFY {
    packType type   = _DEF_MEETING_VIDEO_STOP_NOTIFY;
    int userId      = 0;
    int meetingId   = 0;
    int videoSource = 0;  // STREAM_CAMERA / STREAM_SCREEN
} _STRU_MEETING_VIDEO_STOP_NOTIFY;

typedef struct _STRU_DELETE_FRIEND_RQ {
    packType type = _DEF_DELETE_FRIEND_RQ;
    int friendId  = 0;
} _STRU_DELETE_FRIEND_RQ;

typedef struct _STRU_DELETE_FRIEND_RS {
    packType type = _DEF_DELETE_FRIEND_RS;
    int result    = 1;
    int friendId  = 0;
} _STRU_DELETE_FRIEND_RS;

typedef struct _STRU_FRIEND_STATUS_NOTIFY {
    packType type = _DEF_FRIEND_STATUS_NOTIFY;
    int userId    = 0;
    int status    = 0;
} _STRU_FRIEND_STATUS_NOTIFY;

typedef struct _STRU_FRIEND_REQUEST_ITEM {
    int requestId = 0;
    int fromId    = 0;
    char fromName[_DEF_NAME_LENGTH] = {};
} _STRU_FRIEND_REQUEST_ITEM;

typedef struct _STRU_FRIEND_REPLY_RQ {
    packType type = _DEF_FRIEND_REPLY_RQ;
    int requestId = 0;
    int action    = 0;  // _DEF_REPLY_ACCEPT / _DEF_REPLY_REFUSE
} _STRU_FRIEND_REPLY_RQ;

typedef struct _STRU_FRIEND_REPLY_RS {
    packType type = _DEF_FRIEND_REPLY_RS;
    int requestId = 0;
    int result    = 1;
    int action    = 0;
} _STRU_FRIEND_REPLY_RS;

typedef struct _STRU_MEETING_IDR_REQUEST {
    packType type    = _DEF_MEETING_IDR_REQUEST;
    int meetingId    = 0;
    int targetUserId = 0;
    int videoSource  = 0;
} _STRU_MEETING_IDR_REQUEST;

typedef struct _STRU_MEETING_NACK_RQ {
    packType type               = _DEF_MEETING_NACK_RQ;
    int meetingId               = 0;
    unsigned int ssrc           = 0;
    unsigned short firstLostSeq = 0;
    unsigned short count        = 0;
} _STRU_MEETING_NACK_RQ;

typedef struct _STRU_HEARTBEAT_PING {
    packType type = _DEF_HEARTBEAT_PING;
} _STRU_HEARTBEAT_PING;

typedef struct _STRU_HEARTBEAT_PONG {
    packType type = _DEF_HEARTBEAT_PONG;
} _STRU_HEARTBEAT_PONG;

// 跨平台布局一致性校验
static_assert(sizeof(_STRU_REGISTER_RQ) == 132, "REGISTER_RQ layout mismatch");
static_assert(sizeof(_STRU_LOGIN_RQ) == 100, "LOGIN_RQ layout mismatch");
static_assert(sizeof(_STRU_MEETING_CREATE_RQ) == 24, "MEETING_CREATE_RQ layout mismatch");
static_assert(sizeof(_STRU_MEETING_JOIN_RQ) == 28, "MEETING_JOIN_RQ layout mismatch");
static_assert(sizeof(_STRU_MEETING_JOIN_NOTIFY) == 68, "MEETING_JOIN_NOTIFY layout mismatch");
static_assert(sizeof(_STRU_MEETING_MEMBER_INFO) == 68, "MEETING_MEMBER_INFO layout mismatch");
static_assert(sizeof(_STRU_MEETING_VIDEO_STOP_RQ) == 12, "MEETING_VIDEO_STOP_RQ layout mismatch");
static_assert(sizeof(_STRU_MEETING_VIDEO_STOP_NOTIFY) == 16, "MEETING_VIDEO_STOP_NOTIFY layout mismatch");
