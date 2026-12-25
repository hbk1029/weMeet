#include "net/udp_server.h"
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

using namespace std;

UDPServer::UDPServer() = default;

UDPServer::~UDPServer()
{
    stop();
}

bool UDPServer::start(unsigned short port)
{
    m_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sock < 0) {
        perror("UDPServer socket");
        return false;
    }

    int bufSize = 8 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));
    setsockopt(m_sock, SOL_SOCKET, SO_SNDBUF, &bufSize, sizeof(bufSize));

    // 500ms 读超时：保证停机时收包线程能及时退出，且低流量时也能按秒触发超时检查
    timeval tv{0, 500 * 1000};
    setsockopt(m_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("UDPServer bind");
        close(m_sock);
        m_sock = -1;
        return false;
    }

    m_running = true;
    m_thread = std::thread(&UDPServer::recvLoop, this);

    cout << "UDPServer: listening on port " << port << endl;
    return true;
}

void UDPServer::stop()
{
    m_running = false;
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_sock >= 0) {
        close(m_sock);
        m_sock = -1;
    }
}

uint32_t UDPServer::readBE32(const unsigned char* p)
{
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         |  p[3];
}

uint64_t UDPServer::nowMs()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void UDPServer::handleRtcpRR(const char* buf, int len, Member& receiver, uint64_t now)
{
    int reportCount = buf[0] & 0x1F;
    for (int i = 0; i < reportCount; i++) {
        int offset = 8 + i * 24;  // 跳过 8B RTCP 头，每块报告 24B
        if (offset + 24 > len) break;

        auto* block = reinterpret_cast<const unsigned char*>(buf + offset);
        unsigned int ssrc = readBE32(block);
        auto it = m_ssrcTable.find(ssrc);
        if (it == m_ssrcTable.end()) continue;

        float loss = static_cast<float>(block[4]) / 256.0f;
        uint32_t maxSeq = readBE32(block + 8);
        uint32_t jitterRtp = readBE32(block + 12);
        unsigned int clockRate = (it->second.streamType == STREAM_AUDIO) ? 48000 : 90000;
        float jitterMs = static_cast<float>(jitterRtp) * 1000.0f / static_cast<float>(clockRate);

        receiver.quality.onReport(ssrc, it->second.streamType, it->second.quality,
                                  maxSeq, loss, jitterMs, now);
    }
}

void UDPServer::recvLoop()
{
    char buf[65536];
    uint64_t lastCheckMs = nowMs();

    while (m_running) {
        sockaddr_in fromAddr{};
        socklen_t fromLen = sizeof(fromAddr);
        int len = recvfrom(m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);

        // 每秒检查一次超时未发 RTCP 的成员
        uint64_t now = nowMs();
        if (now > lastCheckMs && now - lastCheckMs >= 1000) {
            lastCheckMs = now;
            lock_guard<mutex> lock(m_mutex);
            for (auto& meetingPair : m_meetings) {
                for (auto& memberPair : meetingPair.second) {
                    memberPair.second.quality.checkTimeout(now);
                }
            }
        }
        if (len < 12) continue;

        // 1. 拆包头：RTCP(pt=200~204, ssrc在+4) / RTP(ssrc在+8)
        auto* raw = reinterpret_cast<const unsigned char*>(buf);
        bool isRtcp = (raw[1] >= 200 && raw[1] <= 204);
        unsigned char pt = isRtcp ? raw[1] : (raw[1] & 0x7F);
        unsigned int ssrc = readBE32(isRtcp ? (raw + 4) : (raw + 8));

        // 2. 锁内：查流归属 → 更新 NAT / 处理 RTCP RR → 筛出转发目标
        vector<sockaddr_in> targets;
        {
            lock_guard<mutex> lock(m_mutex);

            auto sIt = m_ssrcTable.find(ssrc);
            if (sIt == m_ssrcTable.end()) continue;
            const StreamInfo& stream = sIt->second;

            auto mIt = m_meetings.find(stream.meetingId);
            if (mIt == m_meetings.end()) continue;
            auto& members = mIt->second;

            auto senderIt = members.find(stream.userId);
            if (senderIt != members.end()) {
                // 动态 NAT 学习：用本次收包的真实源地址更新发送者地址
                senderIt->second.addr = fromAddr;
                senderIt->second.hasAddr = true;
                // 若是 RTCP 接收报告(201)，喂给发报告者的画质调节器
                if (isRtcp && pt == 201) {
                    handleRtcpRR(buf, len, senderIt->second, now);
                }
            }

            // 筛选同会议其他成员（接收者画质档位过滤）
            for (const auto& kv : members) {
                int targetId = kv.first;
                const Member& receiver = kv.second;
                if (targetId == stream.userId || !receiver.hasAddr) continue;
                if (stream.streamType != STREAM_AUDIO
                        && !receiver.quality.allowVideo(stream.streamType, stream.quality)) {
                    continue;
                }
                targets.push_back(receiver.addr);
            }
        }

        // 3. 锁外：原样转发给同会议目标成员
        for (const auto& addr : targets) {
            sendto(m_sock, buf, len, 0, (const sockaddr*)&addr, sizeof(addr));
        }
    }
}

void UDPServer::addSsrc(const StreamInfo& info)
{
    lock_guard<mutex> lock(m_mutex);
    m_ssrcTable[info.ssrc] = info;
}

void UDPServer::addMember(int userId, int meetingId)
{
    lock_guard<mutex> lock(m_mutex);
    auto& member = m_meetings[meetingId][userId];
    member.hasAddr = false;  // 等待收到该成员首包后自动学习真实 fromAddr
}

void UDPServer::removeUserFromMeeting(int userId, int meetingId)
{
    lock_guard<mutex> lock(m_mutex);

    vector<unsigned int> removedSsrcs;
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.userId == userId && it->second.meetingId == meetingId) {
            removedSsrcs.push_back(it->first);
            it = m_ssrcTable.erase(it);
        } else {
            ++it;
        }
    }

    auto mIt = m_meetings.find(meetingId);
    if (mIt != m_meetings.end()) {
        mIt->second.erase(userId);
        for (auto& kv : mIt->second) {
            for (unsigned int ssrc : removedSsrcs) {
                kv.second.quality.forgetSsrc(ssrc);
            }
        }
        if (mIt->second.empty()) {
            m_meetings.erase(mIt);
        }
    }
}

void UDPServer::clearMeeting(int meetingId)
{
    lock_guard<mutex> lock(m_mutex);
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.meetingId == meetingId) {
            it = m_ssrcTable.erase(it);
        } else {
            ++it;
        }
    }
    m_meetings.erase(meetingId);
}
