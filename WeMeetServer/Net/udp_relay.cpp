#include "udp_relay.h"
#include <iostream>
#include <cstring>
#include <algorithm>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
using namespace std;

UdpRelay::UdpRelay() : m_sock(-1), m_running(false), m_thread(0), m_port(0) {}

UdpRelay::~UdpRelay() { stop(); }

bool UdpRelay::start(unsigned short port)
{
    m_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sock < 0) { perror("UdpRelay socket"); return false; }

    // 设置接收缓冲区 2MB，减少丢包
    int rcvBuf = 2 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("UdpRelay bind");
        close(m_sock);
        return false;
    }

    m_port = port;
    m_running = true;
    pthread_create(&m_thread, nullptr, &UdpRelay::relayThread, this);
    cout << "UdpRelay: listening on port " << port << endl;
    return true;
}

void UdpRelay::stop()
{
    m_running = false;
    if (m_sock >= 0) {
        shutdown(m_sock, SHUT_RDWR);
        close(m_sock);
        m_sock = -1;
    }
    if (m_thread) {
        pthread_join(m_thread, nullptr);
        m_thread = 0;
    }
}

void* UdpRelay::relayThread(void* arg)
{
    auto* self = static_cast<UdpRelay*>(arg);
    char buf[65536];

    while (self->m_running) {
        sockaddr_in fromAddr{};
        socklen_t fromLen = sizeof(fromAddr);
        int len = recvfrom(self->m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (len < 12) continue;

        // 读取 PT 判断包类型：RTP (96-127) vs RTCP (200-204)
        unsigned char pt = buf[1] & 0x7F;
        bool isRtcp = (pt >= 200 && pt <= 204);

        // RTP: SSRC 在偏移 8..11，RTCP: SSRC 在偏移 4..7
        unsigned int ssrc;
        if (isRtcp) {
            ssrc = (static_cast<unsigned int>(buf[4] & 0xFF) << 24)
                 | (static_cast<unsigned int>(buf[5] & 0xFF) << 16)
                 | (static_cast<unsigned int>(buf[6] & 0xFF) << 8)
                 | (buf[7] & 0xFF);
        } else {
            ssrc = (static_cast<unsigned int>(buf[8] & 0xFF) << 24)
                 | (static_cast<unsigned int>(buf[9] & 0xFF) << 16)
                 | (static_cast<unsigned int>(buf[10] & 0xFF) << 8)
                 | (buf[11] & 0xFF);
        }

        static int relayPktCount = 0;
        if (++relayPktCount <= 5 || relayPktCount % 200 == 0)
            printf("[UdpRelay] pkt#%d len=%d ssrc=%u\n", relayPktCount, len, ssrc);

        std::lock_guard<std::mutex> lock(self->m_mutex);

        auto it = self->m_ssrcTable.find(ssrc);
        if (it == self->m_ssrcTable.end()) {
            if (relayPktCount <= 5)
                printf("[UdpRelay] ssrc=%u NOT FOUND tableSize=%zu\n", ssrc, self->m_ssrcTable.size());
            continue;
        }

        int meetingId = it->second.meetingId;
        int senderId = it->second.userId;

        // 更新发送端的实际地址，并自动学习新成员的地址（在当前锁内直接操作）
        it->second.clientAddr = fromAddr;
        {
            auto& v = self->m_meetingAddrs[meetingId];
            bool found = false;
            for (auto& m : v) {
                if (m.first == senderId) { m.second = fromAddr; found = true; break; }
            }
            if (!found) {
                v.push_back({senderId, fromAddr});
                printf("[UdpRelay] auto-learned address for userId=%d meetingId=%d\n", senderId, meetingId);
            }
        }

        auto addrsIt = self->m_meetingAddrs.find(meetingId);
        if (addrsIt == self->m_meetingAddrs.end()) continue;

        if (relayPktCount <= 5 || relayPktCount % 200 == 0)
            printf("[UdpRelay] forwarding to %zu members (excl sender=%d) meetingId=%d\n",
                   addrsIt->second.size(), senderId, meetingId);

        // 转发给会议中除发送者外的所有其他成员
        for (const auto& member : addrsIt->second) {
            if (member.first == senderId) continue;
            sendto(self->m_sock, buf, len, 0,
                   (const sockaddr*)&member.second, sizeof(sockaddr_in));
        }
    }
    return nullptr;
}

void UdpRelay::addSsrc(const SsrcEntry& entry) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ssrcTable[entry.ssrc] = entry;
}

void UdpRelay::removeSsrc(unsigned int ssrc) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ssrcTable.erase(ssrc);
}

void UdpRelay::removeUserFromMeeting(int userId, int meetingId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 移除该用户在该会议中的所有 SSRC 路由
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.userId == userId && it->second.meetingId == meetingId)
            it = m_ssrcTable.erase(it);
        else
            ++it;
    }
    // 移除该用户在会议地址表中的记录
    auto addrIt = m_meetingAddrs.find(meetingId);
    if (addrIt != m_meetingAddrs.end()) {
        auto& v = addrIt->second;
        v.erase(std::remove_if(v.begin(), v.end(),
            [userId](const std::pair<int, sockaddr_in>& p) { return p.first == userId; }), v.end());
    }
}

void UdpRelay::clearMeeting(int meetingId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 移除该会议的所有 SSRC 路由
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.meetingId == meetingId)
            it = m_ssrcTable.erase(it);
        else
            ++it;
    }
    m_meetingAddrs.erase(meetingId);
}

void UdpRelay::addMemberAddr(int userId, int meetingId, const sockaddr_in& addr) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& v = m_meetingAddrs[meetingId];
    // 如果用户已存在，更新地址；否则新增
    for (auto& m : v) {
        if (m.first == userId) { m.second = addr; return; }
    }
    v.push_back({userId, addr});
}
