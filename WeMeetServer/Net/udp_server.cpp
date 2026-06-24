#include "udp_server.h"
#include <iostream>
#include <cstring>
#include <algorithm>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
using namespace std;

UDPServer::UDPServer() : m_sock(-1), m_running(false), m_thread(0), m_port(0) {}

UDPServer::~UDPServer() { uninitNet(); }

bool UDPServer::initNet(unsigned short port)
{
    m_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sock < 0) { perror("UDPServer socket"); return false; }

    // 设置接收缓冲区 2MB，减少丢包
    int rcvBuf = 2 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("UDPServer bind");
        close(m_sock);
        return false;
    }

    m_port = port;
    m_running = true;
    pthread_create(&m_thread, nullptr, &UDPServer::recvThread, this);
    cout << "UDPServer: listening on port " << port << endl;
    return true;
}

void UDPServer::uninitNet()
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

void* UDPServer::recvThread(void* arg)
{
    auto* self = static_cast<UDPServer*>(arg);
    char buf[65536];
    int pktCount = 0;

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

        ++pktCount;

        // 锁内：SSRC 查表、地址更新、拷贝目标列表
        vector<pair<int, sockaddr_in>> targets;
        {
            lock_guard<mutex> lock(self->m_mutex);

            auto it = self->m_ssrcTable.find(ssrc);
            if (it == self->m_ssrcTable.end()) {
                if (pktCount <= 5)
                    printf("[UDPServer] ssrc=%u NOT FOUND tableSize=%zu\n", ssrc, self->m_ssrcTable.size());
                continue;
            }

            int meetingId = it->second.meetingId;
            int senderId = it->second.userId;

            // 更新发送端的实际地址（用于 NAT rebinding 后地址变更）
            it->second.clientAddr = fromAddr;
            for (auto& m : self->m_meetingAddrs[meetingId]) {
                if (m.first == senderId) { m.second = fromAddr; break; }
            }

            auto addrsIt = self->m_meetingAddrs.find(meetingId);
            if (addrsIt == self->m_meetingAddrs.end()) continue;

            for (const auto& member : addrsIt->second) {
                if (member.first != senderId)
                    targets.push_back(member);
            }
        }

        // 锁外：sendto 转发（不阻塞主线程协议分发）
        for (const auto& target : targets) {
            int sent = sendto(self->m_sock, buf, len, 0,
                             (const sockaddr*)&target.second, sizeof(sockaddr_in));
            if (sent < 0 && pktCount <= 5)
                printf("[UDPServer] sendto failed errno=%d userId=%d\n", errno, target.first);
            else if (sent != len && pktCount <= 5)
                printf("[UDPServer] sendto partial %d/%d userId=%d\n", sent, len, target.first);
        }
    }
    return nullptr;
}

void UDPServer::addSsrc(const SsrcEntry& entry) {
    lock_guard<mutex> lock(m_mutex);
    m_ssrcTable[entry.ssrc] = entry;
}

void UDPServer::removeSsrc(unsigned int ssrc) {
    lock_guard<mutex> lock(m_mutex);
    m_ssrcTable.erase(ssrc);
}

void UDPServer::removeUserFromMeeting(int userId, int meetingId) {
    lock_guard<mutex> lock(m_mutex);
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
        v.erase(remove_if(v.begin(), v.end(),
            [userId](const pair<int, sockaddr_in>& p) { return p.first == userId; }), v.end());
    }
}

void UDPServer::clearMeeting(int meetingId) {
    lock_guard<mutex> lock(m_mutex);
    // 移除该会议的所有 SSRC 路由
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.meetingId == meetingId)
            it = m_ssrcTable.erase(it);
        else
            ++it;
    }
    m_meetingAddrs.erase(meetingId);
}

void UDPServer::addMemberAddr(int userId, int meetingId, const sockaddr_in& addr) {
    lock_guard<mutex> lock(m_mutex);
    auto& v = m_meetingAddrs[meetingId];
    // 如果用户已存在，更新地址；否则新增
    for (auto& m : v) {
        if (m.first == userId) { m.second = addr; return; }
    }
    v.push_back({userId, addr});
}
