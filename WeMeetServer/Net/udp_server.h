#pragma once

#include <map>
#include <vector>
#include <set>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <netinet/in.h>
#include <pthread.h>

// SSRC 路由表条目：记录每个媒体流的 SSRC、所属用户/会议、流类型和客户端地址
struct SsrcEntry {
    unsigned int ssrc;
    int userId;
    int meetingId;
    int streamType;  // 0=Audio, 1=CameraLow, 2=ScreenLow, 3=CameraHigh, 4=ScreenHigh
    sockaddr_in clientAddr;
};

// Simulcast 接收端状态：每个接收端的带宽评估和选层决策
struct ReceiverState {
    struct StreamQualityState {
        uint32_t lastExtendedMaxSeq = 0;
        bool hasExtendedMaxSeq = false;
        int highLossCount = 0;
        int lowLossCount = 0;
    };

    float lossRate = 0.0f;       // 当前丢包率 (0.0 ~ 1.0)
    float jitterMs = 0.0f;       // 当前抖动 (ms)
    int   currentLayer = 1;     // 当前选中层 (0=低层, 1=高层)
#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
    int   cameraLayer = 1;
    int   screenLayer = 1;
#endif
    uint64_t lastUpdateMs = 0; // 上次 RTCP 更新时间
    std::map<unsigned int, StreamQualityState> streamQuality;
};

// UDPServer：基于 SSRC 路由表的 UDP 纯转发器 + Simulcast 选层
// - 接收客户端 RTP 包，解析 SSRC，查表后转发给同会议的其他成员
// - 解析 RTCP RR 包，评估每个接收端带宽，为每个接收端独立选层
// - 服务器不编码/解码媒体，仅 recvfrom→sendto 纯转发 + 丢高层包
class UDPServer
{
public:
    UDPServer();
    ~UDPServer();

    bool initNet(unsigned short port);
    void uninitNet();

    void addSsrc(const SsrcEntry& entry);
    void removeSsrc(unsigned int ssrc);
    void removeUserFromMeeting(int userId, int meetingId);
    void clearMeeting(int meetingId);
    void addMemberAddr(int userId, int meetingId, const sockaddr_in& addr);

    // 订阅管理：客户端声明要收哪些发布者的流
    void updateSubscription(int meetingId, int subscriberId, const std::set<int>& publisherIds);
    void removeSubscriber(int meetingId, int subscriberId);
    bool isSubscribed(int meetingId, int subscriberId, int publisherId) const;

    static void* recvThread(void* arg);

private:
    int m_sock;
    std::atomic<bool> m_running;
    pthread_t m_thread;

    std::mutex m_mutex;
    std::map<unsigned int, SsrcEntry> m_ssrcTable;
    std::map<int, std::vector<std::pair<int, sockaddr_in>>> m_meetingAddrs;

    // Simulcast 选层: meetingId → (userId → ReceiverState)
    std::map<int, std::map<int, ReceiverState>> m_receiverStates;

    // 订阅表: meetingId → (subscriberId → 已订阅的 publisherId 集合)
    std::map<int, std::map<int, std::set<int>>> m_subscriptions;

#ifdef FEATURE_RTC_TEST_TELEMETRY
    std::set<unsigned int> m_rtcFirstReceivedSsrcs;
    std::set<unsigned int> m_rtcFirstForwardedSsrcs;
#endif

    unsigned short m_port;

    // 根据 RTCP RR 更新接收端状态 + 选层决策
    void updateReceiverState(int meetingId, int userId, unsigned int reporteeSsrc,
                             uint32_t extendedMaxSeq, float lossRate, float jitterMs,
                             int reporteeStreamType = -1);
    // 获取接收端当前应接收的层 (0=低层, 1=高层)
    int  getCurrentLayer(int meetingId, int userId, int streamType = -1) const;
    // 检查并重置超时的接收端(>10s 无 RTCP → 降到最低层)
    void checkTimeoutReceivers();

    // 大端序读取 32 位整数
    static uint32_t readBE32(const unsigned char* p);
};
