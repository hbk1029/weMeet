#pragma once
#include<memory>
class TCPServer;
#include"../MySQL/mysql.h"
#include"../Net/udp_server.h"
#include<map>
#include<vector>
#include <set>
#include<algorithm>
#include <cstdlib>
#include <mutex>

// NACK 去重 Key：同一 {会议, SSRC, 起始序号} 短时间内只转发一次
struct NackDedupKey {
    int meetingId;
    unsigned int ssrc;
    unsigned short firstLostSeq;
    bool operator<(const NackDedupKey& o) const {
        if (meetingId != o.meetingId) return meetingId < o.meetingId;
        if (ssrc != o.ssrc) return ssrc < o.ssrc;
        return firstLostSeq < o.firstLostSeq;
    }
};

struct NackDedupEntry {
    long long timestamp;        // 上次转发时间 ms
    unsigned short maxCount;    // 已转发过的最大 count（用于覆盖判断）
};

// 成员 UDP/SSRC 信息（用于通知新加入者，Simulcast 每源2层）
struct MemberUdpInfo {
    unsigned short udpPort;
    unsigned int ssrcAudio;
    unsigned int ssrcCameraLow;
    unsigned int ssrcCameraHigh;
    unsigned int ssrcScreenLow;
    unsigned int ssrcScreenHigh;
};

class Kernel;
typedef void (Kernel::*ProtocolHandler)(const char* data, int len, int sockfd);

class Kernel {
public:
    std::unique_ptr<TCPServer> m_pTcpServer;
    std::unique_ptr<UDPServer> m_pUdpServer;
    MySQL m_sql;
    ProtocolHandler m_protocol[_DEF_PROTOCOL_COUNT];
    std::map<int, int> m_mapIdToSockfd;
    std::mutex m_mutex;
    std::map<int, std::vector<int>> m_mapMeetingMembers;
    std::map<int, std::set<int>> m_mapMutedUsers;  // meetingId → 被禁言 userId 集合
    // meetingId → (userId → UDP/SSRC 信息)
    std::map<int, std::map<int, MemberUdpInfo>> m_mapMemberUdp;
    std::map<NackDedupKey, NackDedupEntry> m_nackDedup;       // NACK 去重表
#ifdef FEATURE_TCP_REJOIN_TRACKING
    // Serializes old-socket cleanup with new-socket rejoin installation so a
    // late cleanup cannot delete freshly restored DB/UDP state.
    std::mutex m_disconnectRejoinMutex;
    // (meetingId, userId) entries are created only for unexpected TCP loss.
    // A successful join consumes the marker; explicit leave/end paths clear it.
    std::set<std::pair<int, int>> m_recentlyDisconnectedMembers;
#endif

private:
    Kernel();
    ~Kernel();

public:
    static Kernel* m_pKernel;

    static Kernel* getInstance();
    void setProtocol();
    bool startServer();
    void runServer();
    void endServer();
    void dealData(const char* data, int len, int sockfd);

    void dealRegisterRq(const char* data, int len, int sockfd);
    void dealLoginRq(const char* data, int len, int sockfd);
    void dealAddFriendRq(const char* data, int len, int sockfd);
    void dealAddFriendRs(const char* data, int len, int sockfd);

    void getUserInfoAndFriendInfo(int userId);
    void getInfoById(int userId, _STRU_FRIEND_INFO* info);
    // --- 会议处理函数 ---
    void dealMeetingCreateRq(const char* data, int len, int sockfd);
    void dealMeetingJoinRq(const char* data, int len, int sockfd);
    void dealMeetingExitRq(const char* data, int len, int sockfd);
    void dealMeetingChatRq(const char* data, int len, int sockfd);
    void dealUserChatRq(const char* data, int len, int sockfd);      // 一对一私聊
    void dealMeetingAudioRq(const char* data, int len, int sockfd);
    void dealMeetingVideoRq(const char* data, int len, int sockfd);
    void dealGetFriendRequestsRq(const char* data, int len, int sockfd);
    void dealFriendRequestActionRq(const char* data, int len, int sockfd);
    void dealMeetingEndRq(const char* data, int len, int sockfd);
    void dealMeetingKickRq(const char* data, int len, int sockfd);
    void dealMeetingMuteRq(const char* data, int len, int sockfd);
    void dealDeleteFriendRq(const char* data, int len, int sockfd);
    void dealMeetingIdrRequest(const char* data, int len, int sockfd);  // IDR 关键帧请求转发
    void dealMeetingNackRq(const char* data, int len, int sockfd);     // NACK 丢包重传转发
    void dealMeetingSubscribeRq(const char* data, int len, int sockfd); // 订阅请求
    void dealHeartbeatPing(const char* data, int len, int sockfd);
    void broadcastFriendStatus(int userId, int status);
    void handleDisconnect(int sockfd);

    void registerSsrc(unsigned int ssrcAudio, unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                       unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh,
                       int userId, int meetingId);
    bool isMeetingCreator(int meetingId, int userId);
    int  getMeetingCreator(int meetingId);       // 查询会议主持人 userId
    void removeMember(int meetingId, int userId);
    int generateMeetingCode();
    void broadcastToMeeting(int meetingCode, const char* data, int len, int excludeSockfd);
};
