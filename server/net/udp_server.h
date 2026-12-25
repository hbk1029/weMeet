#pragma once

#include "net/quality_control.h"
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <thread>

// 单条媒体流的登记信息（进会时由 Kernel 注册）
struct StreamInfo {
    unsigned int ssrc;
    int userId;
    int meetingId;
    StreamType streamType;  // 复用 common/protocol.h：STREAM_CAMERA / STREAM_SCREEN / STREAM_AUDIO
    VideoQuality quality;   // 视频画质档位：QUALITY_LOW / QUALITY_HIGH
};

// UDPServer：基于 SSRC 路由表的 UDP 媒体转发器（收包 → 更新 NAT / 处理 RTCP RR → 过滤转发）
class UDPServer {
public:
    UDPServer();
    ~UDPServer();

    bool start(unsigned short port);
    void stop();

    void addSsrc(const StreamInfo& info);
    void addMember(int userId, int meetingId);
    void removeUserFromMeeting(int userId, int meetingId);
    void clearMeeting(int meetingId);

private:
    struct Member {
        sockaddr_in addr{};
        bool hasAddr = false;
        QualityControl quality;    // 该接收者的视频画质调节器
    };

    void recvLoop();
    static uint32_t readBE32(const unsigned char* p);
    static uint64_t nowMs();
    void handleRtcpRR(const char* buf, int len, Member& receiver, uint64_t now);

    int m_sock = -1;
    std::atomic<bool> m_running{false};
    std::thread m_thread;

    std::mutex m_mutex;
    std::map<unsigned int, StreamInfo> m_ssrcTable;   // ssrc → 归属信息
    std::map<int, std::map<int, Member>> m_meetings;  // meetingId → (userId → 成员转发资料)
};
