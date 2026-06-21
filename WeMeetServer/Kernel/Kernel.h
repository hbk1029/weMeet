#pragma once
#include"../Mediator/INetMediator.h"
#include"../MySQL/MySQL.h"
#include"../Net/udp_relay.h"
#include<map>
#include<vector>
#include <set>
#include<algorithm>
#include <cstdlib>
#include <mutex>
using namespace std;

// 成员 UDP/SSRC 信息（用于通知新加入者）
struct MemberUdpInfo {
    unsigned short udpPort;
    unsigned int ssrcAudio;
    unsigned int ssrcCamera;
    unsigned int ssrcScreen;
};

class Kernel;
typedef void (Kernel::*ProtocolHandler)(char* data, int len, int sockfd);

class Kernel {
public:
    INetMediator* m_pMediator;
    UdpRelay* m_pUdpRelay;
    MySQL m_sql;
    ProtocolHandler m_protocol[_DEF_PROTOCOL_COUNT];
    map<int, int> m_mapIdToSockfd;
    mutex m_mutex;
    map<int, vector<int>> m_mapMeetingMembers;
    map<int, set<int>> m_mapMutedUsers;  // meetingId → 被禁言 userId 集合
    // meetingId → (userId → UDP/SSRC 信息)
    map<int, map<int, MemberUdpInfo>> m_mapMemberUdp;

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
    void dealData(char* data, int len, int sockfd);

    void dealRegisterRq(char* data, int len, int sockfd);
    void dealLoginRq(char* data, int len, int sockfd);
    void dealAddFriendRq(char* data, int len, int sockfd);
    void dealAddFriendRs(char* data, int len, int sockfd);

    void getUserInfoAndFriendInfo(int userId);
    void getInfoById(int userId, _STRU_FRIEND_INFO* info);
    // --- 会议处理函数 ---
    void dealMeetingCreateRq(char* data, int len, int sockfd);
    void dealMeetingJoinRq(char* data, int len, int sockfd);
    void dealMeetingExitRq(char* data, int len, int sockfd);
    void dealMeetingChatRq(char* data, int len, int sockfd);
    void dealUserChatRq(char* data, int len, int sockfd);      // 一对一私聊
    void dealMeetingAudioRq(char* data, int len, int sockfd);
    void dealMeetingVideoRq(char* data, int len, int sockfd);
    void dealGetFriendRequestsRq(char* data, int len, int sockfd);
    void dealFriendRequestActionRq(char* data, int len, int sockfd);
    void dealMeetingEndRq(char* data, int len, int sockfd);
    void dealMeetingKickRq(char* data, int len, int sockfd);
    void dealMeetingMuteRq(char* data, int len, int sockfd);
    void dealDeleteFriendRq(char* data, int len, int sockfd);
    void dealMeetingIdrRequest(char* data, int len, int sockfd);  // IDR 关键帧请求转发
    void dealMeetingNackRq(char* data, int len, int sockfd);     // NACK 丢包重传转发
    void broadcastFriendStatus(int userId, int status);
    void handleDisconnect(int sockfd);

    int generateMeetingCode();
    void broadcastToMeeting(int meetingCode, char* data, int len, int excludeSockfd);
};
