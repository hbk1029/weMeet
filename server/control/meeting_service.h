#pragma once
#include <map>
#include <mutex>
#include <string>
#include <vector>

class TCPServer;
class UDPServer;
class MySQL;
class OnlineUsers;

// 会议服务：管理会议进出、会控与聊天、媒体控制转发及离线退会
class MeetingService
{
public:
    MeetingService(TCPServer& tcpServer, UDPServer* udpServer, MySQL& sql,
                   OnlineUsers& onlineUsers);

    // ---- 1. 会议进出（已过门禁，userId 为服务端可信身份）----
    void handleCreate(const char* data, int len, int sockfd, int userId);
    void handleJoin(const char* data, int len, int sockfd, int userId);
    void handleExit(const char* data, int len, int sockfd, int userId);
    void handleEnd(const char* data, int len, int sockfd, int userId);

    // ---- 2. 会控与聊天 ----
    void handleKick(const char* data, int len, int sockfd, int userId);
    void handleMute(const char* data, int len, int sockfd, int userId);
    void handleChat(const char* data, int len, int sockfd, int userId);

    // ---- 3. 媒体控制转发（走 TCP，音视频数据走 UDP）----
    void handleStopVideo(const char* data, int len, int sockfd, int userId);
    void handleKeyFrame(const char* data, int len, int sockfd, int userId);
    void handleNack(const char* data, int len, int sockfd, int userId);

    // ---- 4. 供 Kernel 断线 / 顶号回调统一调用 ----
    void onUserOffline(int userId);

private:
    // 单个参会成员的全部内存状态（与 UDPServer::Member 对齐）
    struct Member {
        bool           muted          = false;
        unsigned int   ssrcAudio      = 0;
        unsigned int   ssrcCameraLow  = 0;
        unsigned int   ssrcCameraHigh = 0;
        unsigned int   ssrcScreenLow  = 0;
        unsigned int   ssrcScreenHigh = 0;

        bool hasSsrc(unsigned int ssrc) const {
            return ssrc != 0 && (ssrc == ssrcAudio || ssrc == ssrcCameraLow
                              || ssrc == ssrcCameraHigh || ssrc == ssrcScreenLow
                              || ssrc == ssrcScreenHigh);
        }
    };

    // 最近 100ms 转发过的 NACK 记录（多人同时丢同一批包时去重）
    struct NackRecord {
        int            meetingId    = 0;
        unsigned int   ssrc         = 0;
        unsigned short firstLostSeq = 0;
        unsigned short count        = 0;
        long long      timeMs       = 0;
    };

    void sendToUser(int userId, const char* data, int len);
    void broadcast(int meetingId, const char* data, int len, int excludeUserId = 0);
    bool isMember(int meetingId, int userId);
    std::string getUserName(int userId);
    int  getCreatorId(int meetingId);
    int  generateMeetingCode();
    void registerMedia(int meetingId, int userId, const Member& member);
    bool isDuplicateNack(int meetingId, unsigned int ssrc,
                         unsigned short firstLostSeq, unsigned short count);
    bool leaveMeeting(int meetingId, int userId);
    void destroyMeeting(int meetingId);

    TCPServer&   m_tcpServer;
    UDPServer*   m_udpServer;
    MySQL&       m_sql;
    OnlineUsers& m_onlineUsers;

    std::mutex m_meetingMutex;  // 串行化建会/入会/退会/毁房/踢人/断线
    std::mutex m_dataMutex;     // 保护下方两张内存表（加锁顺序：先 m_meetingMutex 后 m_dataMutex）
    std::map<int, std::map<int, Member>> m_meetings;    // meetingId → (userId → 成员资料)
    std::vector<NackRecord>              m_recentNacks; // 最近 100ms 的 NACK 去重记录
};
