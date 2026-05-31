#ifndef UDP_RELAY_H
#define UDP_RELAY_H

#include <map>
#include <vector>
#include <mutex>
#include <atomic>
#include <netinet/in.h>
#include <pthread.h>

// SSRC 路由表条目：记录每个媒体流的 SSRC、所属用户/会议、流类型和客户端地址
struct SsrcEntry {
    unsigned int ssrc;
    int userId;
    int meetingId;
    int streamType;  // 0=Audio, 1=Camera, 2=Screen
    sockaddr_in clientAddr;
};

// UdpRelay：基于 SSRC 路由表的 UDP 纯转发器
// - 接收客户端 RTP 包，解析 SSRC，查表后转发给同会议的其他成员
// - 服务器不编码/解码媒体，仅 recvfrom→sendto 纯转发
class UdpRelay
{
public:
    UdpRelay();
    ~UdpRelay();

    // 启动 UDP 监听，绑定指定端口，创建转发线程
    bool start(unsigned short port);
    // 停止转发，关闭 socket，等待线程退出
    void stop();

    // 添加一条 SSRC 路由（客户端开始推流时调用）
    void addSsrc(const SsrcEntry& entry);
    // 移除指定 SSRC 的路由（停止推流时调用）
    void removeSsrc(unsigned int ssrc);
    // 移除某用户在指定会议中的所有路由（用户退出时调用）
    void removeUserFromMeeting(int userId, int meetingId);
    // 清理整个会议的路由表（会议结束时调用）
    void clearMeeting(int meetingId);
    // 添加/更新会议成员的 UDP 地址（用于转发目标）
    void addMemberAddr(int userId, int meetingId, const sockaddr_in& addr);

    // 转发线程入口（pthread callback）
    static void* relayThread(void* arg);

private:
    int m_sock;
    std::atomic<bool> m_running;
    pthread_t m_thread;

    // 保护 SSRC 表和会议地址表的互斥锁
    std::mutex m_mutex;
    // SSRC → 路由条目
    std::map<unsigned int, SsrcEntry> m_ssrcTable;
    // meetingId → [(userId, clientAddr), ...]
    std::map<int, std::vector<std::pair<int, sockaddr_in>>> m_meetingAddrs;

    unsigned short m_port;
};

#endif
