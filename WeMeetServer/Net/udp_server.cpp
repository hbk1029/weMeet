#include "udp_server.h"
#include <iostream>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <tuple>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <arpa/inet.h>
#ifdef FEATURE_RTC_TEST_TELEMETRY
#include "../Telemetry/rtc_event_writer.h"
#endif
using namespace std;

#ifdef FEATURE_RTC_TEST_TELEMETRY
namespace {

struct RtcForwardWindowCounters {
    int64_t packets = 0;
    int64_t bytes = 0;
    int64_t sendErrors = 0;
};

uint64_t rtcSteadyMs()
{
    return static_cast<uint64_t>(chrono::duration_cast<chrono::milliseconds>(
        chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace
#endif

UDPServer::UDPServer() : m_sock(-1), m_running(false), m_thread(0), m_port(0) {}

UDPServer::~UDPServer() { uninitNet(); }

bool UDPServer::initNet(unsigned short port)
{
    m_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sock < 0) { perror("UDPServer socket"); return false; }

    int bufSize = 8 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, &bufSize, sizeof(bufSize));
    setsockopt(m_sock, SOL_SOCKET, SO_SNDBUF, &bufSize, sizeof(bufSize));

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

uint32_t UDPServer::readBE32(const unsigned char* p)
{
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         |  p[3];
}

void UDPServer::updateReceiverState(int meetingId, int userId,
                                     unsigned int reporteeSsrc,
                                     uint32_t extendedMaxSeq,
                                     float lossRate, float jitterMs,
                                     int reporteeStreamType)
{
    auto& st = m_receiverStates[meetingId][userId];
    auto& quality = st.streamQuality[reporteeSsrc];

    // A source that was not forwarded in the selected simulcast layer keeps
    // emitting an unchanged RR block. It is not a fresh network observation
    // and must not advance the consecutive-good/bad counters.
    if (quality.hasExtendedMaxSeq
            && quality.lastExtendedMaxSeq == extendedMaxSeq) {
        return;
    }
    quality.lastExtendedMaxSeq = extendedMaxSeq;
    quality.hasExtendedMaxSeq = true;

    st.lossRate = lossRate;
    st.jitterMs = jitterMs;

    struct timeval tv;
    gettimeofday(&tv, nullptr);
    st.lastUpdateMs = static_cast<uint64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;

#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
    int& selectedLayer = (reporteeStreamType == 2 || reporteeStreamType == 4)
            ? st.screenLayer : st.cameraLayer;
#else
    int& selectedLayer = st.currentLayer;
#endif

    // ──── 降层条件 (任一满足) ────
    if (lossRate > 0.08f || jitterMs > 50.0f) {
        quality.highLossCount++;
        quality.lowLossCount = 0;
        if (quality.highLossCount >= 2 && selectedLayer > 0) {
            selectedLayer--;
#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
            quality.highLossCount = 0;
            quality.lowLossCount = 0;
#else
            for (auto& item : st.streamQuality) {
                item.second.highLossCount = 0;
                item.second.lowLossCount = 0;
            }
#endif
            printf("[UDPServer] LAYER_DOWN meetingId=%d userId=%d layer=%d loss=%.3f jitter=%.1f\n",
                   meetingId, userId, selectedLayer, lossRate, jitterMs);
        }
    }
    // ──── 升层条件 (全部满足) ────
    else if (lossRate < 0.02f && jitterMs < 20.0f) {
        quality.lowLossCount++;
        quality.highLossCount = 0;
        if (quality.lowLossCount >= 5 && selectedLayer < 1) {
            selectedLayer++;
#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
            quality.highLossCount = 0;
            quality.lowLossCount = 0;
#else
            for (auto& item : st.streamQuality) {
                item.second.highLossCount = 0;
                item.second.lowLossCount = 0;
            }
#endif
            printf("[UDPServer] LAYER_UP meetingId=%d userId=%d layer=%d loss=%.3f jitter=%.1f\n",
                   meetingId, userId, selectedLayer, lossRate, jitterMs);
        }
    }
    else {
        quality.highLossCount = 0;
        quality.lowLossCount = 0;
    }
}

int UDPServer::getCurrentLayer(int meetingId, int userId, int streamType) const
{
    auto mIt = m_receiverStates.find(meetingId);
    if (mIt == m_receiverStates.end()) return 1;  // 默认高层，RTCP 反馈丢包后降级
    auto uIt = mIt->second.find(userId);
    if (uIt == mIt->second.end()) return 1;
#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
    if (streamType == 2 || streamType == 4) return uIt->second.screenLayer;
    if (streamType == 1 || streamType == 3) return uIt->second.cameraLayer;
#endif
    return uIt->second.currentLayer;
}

void UDPServer::checkTimeoutReceivers()
{
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    uint64_t nowMs = static_cast<uint64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;

    for (auto& mkv : m_receiverStates) {
        for (auto& ukv : mkv.second) {
            auto& st = ukv.second;
            if (nowMs - st.lastUpdateMs > 10000) {
#ifdef FEATURE_INDEPENDENT_SIMULCAST_LAYERS
                if (st.cameraLayer > 0 || st.screenLayer > 0) {
                    st.cameraLayer = 0;
                    st.screenLayer = 0;
#else
                if (st.currentLayer > 0) {
                    st.currentLayer = 0;
#endif
                    for (auto& item : st.streamQuality) {
                        item.second.highLossCount = 0;
                        item.second.lowLossCount = 0;
                    }
                    printf("[UDPServer] LAYER_TIMEOUT meetingId=%d userId=%d → layer=0\n",
                           mkv.first, ukv.first);
                }
            }
        }
    }
}

void* UDPServer::recvThread(void* arg)
{
    auto* self = static_cast<UDPServer*>(arg);
    char buf[65536];
    int pktCount = 0;
    int timeoutCheckCounter = 0;
    int fwdCount = 0; // 转发成功计数

#ifdef FEATURE_RTC_TEST_TELEMETRY
    using ReceiveKey = tuple<int, int, unsigned int, int>;
    using ForwardKey = tuple<int, int, int, unsigned int, int>;
    map<ReceiveKey, RtcForwardWindowCounters> receiveWindows;
    map<ForwardKey, RtcForwardWindowCounters> forwardWindows;
    uint64_t telemetryWindowStartedMs = rtcSteadyMs();
    int64_t windowPacketsReceived = 0;
    int64_t windowBytesReceived = 0;
    int64_t windowPacketsForwarded = 0;
    int64_t windowBytesForwarded = 0;
    int64_t windowSendErrors = 0;
    int actualRcvbuf = 0;
    int actualSndbuf = 0;
    socklen_t socketOptionLength = sizeof(int);
    if (getsockopt(self->m_sock, SOL_SOCKET, SO_RCVBUF,
                   &actualRcvbuf, &socketOptionLength) != 0) {
        actualRcvbuf = -1;
    }
    socketOptionLength = sizeof(int);
    if (getsockopt(self->m_sock, SOL_SOCKET, SO_SNDBUF,
                   &actualSndbuf, &socketOptionLength) != 0) {
        actualSndbuf = -1;
    }

    auto emitForwardWindows = [&](bool force) {
        const uint64_t nowMs = rtcSteadyMs();
        const uint64_t elapsedMs = nowMs - telemetryWindowStartedMs;
        if (!force && elapsedMs < 1000) return;
        if (receiveWindows.empty() && forwardWindows.empty()
                && windowSendErrors == 0) {
            telemetryWindowStartedMs = nowMs;
            return;
        }

        for (const auto& item : receiveWindows) {
            RtcServerTelemetry::Event event;
            event.name = "server_receive_snapshot";
            event.result = "observed";
            event.roomId = get<0>(item.first);
            event.userId = get<1>(item.first);
            event.ssrc = get<2>(item.first);
            event.streamType = RtcServerTelemetry::streamTypeName(get<3>(item.first));
            event.direction = "receive";
            event.windowDurationMs = static_cast<int64_t>(elapsedMs);
            event.packetsReceived = item.second.packets;
            event.bytesReceived = item.second.bytes;
            RtcServerTelemetry::EventWriter::instance().emit(event);
        }
        for (const auto& item : forwardWindows) {
            RtcServerTelemetry::Event event;
            event.name = "server_forward_snapshot";
            event.result = item.second.sendErrors > 0 ? "partial" : "observed";
            event.roomId = get<0>(item.first);
            event.userId = get<1>(item.first);
            event.subscriberId = get<2>(item.first);
            event.ssrc = get<3>(item.first);
            event.streamType = RtcServerTelemetry::streamTypeName(get<4>(item.first));
            event.direction = "send";
            event.windowDurationMs = static_cast<int64_t>(elapsedMs);
            event.packetsForwarded = item.second.packets;
            event.bytesForwarded = item.second.bytes;
            event.sendErrors = item.second.sendErrors;
            RtcServerTelemetry::EventWriter::instance().emit(event);
        }

        RtcServerTelemetry::Event socketEvent;
        socketEvent.name = "server_udp_socket_snapshot";
        socketEvent.result = windowSendErrors > 0 ? "partial" : "observed";
        socketEvent.direction = "process";
        socketEvent.windowDurationMs = static_cast<int64_t>(elapsedMs);
        socketEvent.packetsReceived = windowPacketsReceived;
        socketEvent.bytesReceived = windowBytesReceived;
        socketEvent.packetsForwarded = windowPacketsForwarded;
        socketEvent.bytesForwarded = windowBytesForwarded;
        socketEvent.sendErrors = windowSendErrors;
        socketEvent.socketRcvbufBytes = actualRcvbuf;
        socketEvent.socketSndbufBytes = actualSndbuf;
        RtcServerTelemetry::EventWriter::instance().emit(socketEvent);

        receiveWindows.clear();
        forwardWindows.clear();
        windowPacketsReceived = 0;
        windowBytesReceived = 0;
        windowPacketsForwarded = 0;
        windowBytesForwarded = 0;
        windowSendErrors = 0;
        telemetryWindowStartedMs = nowMs;
    };
#endif

    while (self->m_running) {
        sockaddr_in fromAddr{};
        socklen_t fromLen = sizeof(fromAddr);
        int len = recvfrom(self->m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (len < 12) continue;

        // 注意：RTCP PT 在 byte[1] 不掩码(200-204), RTP PT 在 byte[1]&0x7F(96-98)
        unsigned char rawPt = buf[1];
        bool isRtcp = (rawPt >= 200 && rawPt <= 204);
        unsigned char pt = isRtcp ? rawPt : (rawPt & 0x7F);

        unsigned int ssrc;
        if (isRtcp) {
            ssrc = readBE32(reinterpret_cast<unsigned char*>(buf + 4));
        } else {
            ssrc = readBE32(reinterpret_cast<unsigned char*>(buf + 8));
        }

        ++pktCount;

        // 诊断：打印前10个包的详细SSRC信息 + 每100包统计
        if (pktCount <= 10) {
            printf("[UDPServer] pkt#%d ssrc=%u pt=%d isRtcp=%d tableSize=%zu\n",
                   pktCount, ssrc, pt, isRtcp, self->m_ssrcTable.size());
        }
        // 打印表中注册的SSRC（表大小变化时）
        static size_t lastTableSize = 0;
        if (self->m_ssrcTable.size() != lastTableSize) {
            lastTableSize = self->m_ssrcTable.size();
            printf("[UDPServer] TABLE_DUMP size=%zu:", lastTableSize);
            for (const auto& kv : self->m_ssrcTable) {
                printf(" %u(%d)", kv.first, kv.second.streamType);
            }
            printf("\n");
        }
        if (pktCount % 100 == 0) {
            printf("[UDPServer] DIAG pktCount=%d fwdCount=%d tableSize=%zu pt=%d isRtcp=%d lastSsrc=%u\n",
                   pktCount, fwdCount, self->m_ssrcTable.size(), pt, isRtcp, ssrc);
        }

        {
            lock_guard<mutex> lock(self->m_mutex);

            auto it = self->m_ssrcTable.find(ssrc);
            if (it == self->m_ssrcTable.end()) {
                if (pktCount <= 5)
                    printf("[UDPServer] ssrc=%u NOT FOUND tableSize=%zu\n", ssrc, self->m_ssrcTable.size());
                continue;
            }

            int meetingId = it->second.meetingId;
            int senderId  = it->second.userId;
            int streamType = it->second.streamType;

#ifdef FEATURE_RTC_TEST_TELEMETRY
            if (!isRtcp) {
                auto& received = receiveWindows[make_tuple(
                    meetingId, senderId, ssrc, streamType)];
                ++received.packets;
                received.bytes += len;
                ++windowPacketsReceived;
                windowBytesReceived += len;
            }
            if (!isRtcp && self->m_rtcFirstReceivedSsrcs.insert(ssrc).second) {
                RtcServerTelemetry::Event received;
                received.name = "server_first_rtp_received";
                received.result = "success";
                received.roomId = meetingId;
                received.userId = senderId;
                received.ssrc = ssrc;
                received.streamType = RtcServerTelemetry::streamTypeName(streamType);
                received.direction = "receive";
                RtcServerTelemetry::EventWriter::instance().emit(received, true);
            }
#endif

            // ──── RTCP RR 解析 + 选层更新 ────
            if (isRtcp && pt == 201) {  // PT=201 = Receiver Report
                // reporter SSRC 在 buf[4..7]
                unsigned int reporterSsrc = readBE32(reinterpret_cast<unsigned char*>(buf + 4));
                // 通过 reporter SSRC 查找对应的 userId
                int reporterId = -1;
                auto repIt = self->m_ssrcTable.find(reporterSsrc);
                if (repIt != self->m_ssrcTable.end()) {
                    reporterId = repIt->second.userId;
                }

                // 解析 RR 中的 report blocks
                int rc = buf[0] & 0x1F;  // reception report count
                for (int i = 0; i < rc; i++) {
                    int offset = 8 + i * 24;  // 跳过 8B RTCP header
                    if (offset + 24 > len) break;

#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
                    // RFC 3550 report block:
                    //   +0 reportee SSRC, +4 fraction lost, +12 interarrival jitter.
                    // Jitter is expressed in the reported RTP stream's clock units,
                    // while the layer selector thresholds are in milliseconds.
                    unsigned int reporteeSsrc = readBE32(
                        reinterpret_cast<unsigned char*>(buf + offset));
                    float fracLost = static_cast<unsigned char>(buf[offset + 4]) / 256.0f;
                    uint32_t extendedMaxSeq = readBE32(
                        reinterpret_cast<unsigned char*>(buf + offset + 8));
                    uint32_t jitterRtp = readBE32(
                        reinterpret_cast<unsigned char*>(buf + offset + 12));
                    unsigned int clockRate = 90000;
                    auto reporteeIt = self->m_ssrcTable.find(reporteeSsrc);
                    if (reporteeIt != self->m_ssrcTable.end()
                            && reporteeIt->second.streamType == 0) {
                        clockRate = 48000;
                    }
                    float jitter = static_cast<float>(jitterRtp) * 1000.0f
                                 / static_cast<float>(clockRate);
#else
                    float fracLost = static_cast<unsigned char>(buf[offset + 12]) / 256.0f;
                    float jitter = static_cast<float>(readBE32(
                        reinterpret_cast<unsigned char*>(buf + offset + 20)));
#endif

                    // Only feedback for the video layer that is currently
                    // forwarded is eligible for layer selection. Audio and the
                    // suppressed simulcast layer otherwise turn intentional
                    // sequence gaps into a false congestion loop.
                    if (reporterId > 0 && reporteeIt != self->m_ssrcTable.end()) {
                        int reporteeType = reporteeIt->second.streamType;
                        bool isVideo = reporteeType >= 1 && reporteeType <= 4;
                        bool isHighLayer = reporteeType >= 3;
                        int selectedLayer = self->getCurrentLayer(
                            meetingId, reporterId, reporteeType);
                        if (isVideo && static_cast<int>(isHighLayer) == selectedLayer) {
                            self->updateReceiverState(meetingId, reporterId,
                                reporteeSsrc, extendedMaxSeq, fracLost, jitter,
                                reporteeType);
                        }
                    }
                }
            }

            // ──── Simulcast 选层过滤 ────
            // streamType: 0=Audio, 1=CameraLow, 2=ScreenLow, 3=CameraHigh, 4=ScreenHigh
            // 音频始终转发; 视频只转发选中层（getCurrentLayer: 0=低层, 1=高层）

            // 更新发送端地址，构建目标列表
            it->second.clientAddr = fromAddr;
            for (auto& m : self->m_meetingAddrs[meetingId]) {
                if (m.first == senderId) { m.second = fromAddr; break; }
            }

            auto addrsIt = self->m_meetingAddrs.find(meetingId);
            if (addrsIt == self->m_meetingAddrs.end()) {
                if (fwdCount == 0 && pktCount <= 5)
                    printf("[UDPServer] NO MEETING meetingId=%d\n", meetingId);
                continue;
            }

            // 锁内：构建转发目标（订阅过滤 → 选层过滤）
            vector<pair<int, sockaddr_in>> targets;
            for (const auto& member : addrsIt->second) {
                if (member.first == senderId) continue;

                // 第一道门：订阅过滤 —— 仅当接收端订阅了发送端才转发
                if (!self->isSubscribed(meetingId, member.first, senderId))
                    continue;

                // 音频：始终转发
                if (streamType == 0) {
                    targets.push_back(member);
                    continue;
                }

                // 视频：只转发接收端选中层
                int targetLayer = self->getCurrentLayer(
                    meetingId, member.first, streamType);
                bool isHighLayer = (streamType >= 3);  // CameraHigh=3, ScreenHigh=4
                if ((int)isHighLayer == targetLayer) {
                    targets.push_back(member);
                }
            }

            // 锁内：sendto 转发
            if (targets.empty() && fwdCount == 0 && pktCount <= 5)
                printf("[UDPServer] NO TARGETS meetingId=%d senderId=%d addrCount=%zu streamType=%d\n",
                       meetingId, senderId, addrsIt->second.size(), streamType);
#ifdef FEATURE_RTC_TEST_TELEMETRY
            bool forwardedThisPacket = false;
#endif
            for (const auto& target : targets) {
                int sent = sendto(self->m_sock, buf, len, 0,
                                 (const sockaddr*)&target.second, sizeof(sockaddr_in));
                if (sent < 0 && fwdCount <= 5)
                    printf("[UDPServer] sendto failed errno=%d userId=%d\n", errno, target.first);
                if (sent >= 0) {
                    ++fwdCount;
#ifdef FEATURE_RTC_TEST_TELEMETRY
                    if (!isRtcp) {
                        forwardedThisPacket = true;
                        auto& forwarded = forwardWindows[make_tuple(
                            meetingId, senderId, target.first, ssrc, streamType)];
                        ++forwarded.packets;
                        forwarded.bytes += sent;
                        ++windowPacketsForwarded;
                        windowBytesForwarded += sent;
                    }
#endif
                }
#ifdef FEATURE_RTC_TEST_TELEMETRY
                else if (!isRtcp) {
                    auto& forwarded = forwardWindows[make_tuple(
                        meetingId, senderId, target.first, ssrc, streamType)];
                    ++forwarded.sendErrors;
                    ++windowSendErrors;
                }
#endif
            }
#ifdef FEATURE_RTC_TEST_TELEMETRY
            if (!isRtcp && forwardedThisPacket
                    && self->m_rtcFirstForwardedSsrcs.insert(ssrc).second) {
                RtcServerTelemetry::Event forwarded;
                forwarded.name = "server_first_rtp_forwarded";
                forwarded.result = "success";
                forwarded.roomId = meetingId;
                forwarded.userId = senderId;
                forwarded.ssrc = ssrc;
                forwarded.streamType = RtcServerTelemetry::streamTypeName(streamType);
                forwarded.direction = "send";
                RtcServerTelemetry::EventWriter::instance().emit(forwarded, true);
            }
#endif
        }

#ifdef FEATURE_RTC_TEST_TELEMETRY
        // Build and enqueue the once-per-second evidence after releasing the
        // routing mutex so telemetry cannot extend the media routing critical
        // section as the number of publisher/subscriber paths grows.
        emitForwardWindows(false);
#endif

        // 每 ~100 包检查一次超时接收端
        if (++timeoutCheckCounter >= 100) {
            timeoutCheckCounter = 0;
            self->checkTimeoutReceivers();
        }
    }
#ifdef FEATURE_RTC_TEST_TELEMETRY
    emitForwardWindows(true);
#endif
    return nullptr;
}

void UDPServer::addSsrc(const SsrcEntry& entry) {
    lock_guard<mutex> lock(m_mutex);
    m_ssrcTable[entry.ssrc] = entry;
}

void UDPServer::removeSsrc(unsigned int ssrc) {
    lock_guard<mutex> lock(m_mutex);
    m_ssrcTable.erase(ssrc);
#ifdef FEATURE_RTC_TEST_TELEMETRY
    m_rtcFirstReceivedSsrcs.erase(ssrc);
    m_rtcFirstForwardedSsrcs.erase(ssrc);
#endif
}

void UDPServer::removeUserFromMeeting(int userId, int meetingId) {
    lock_guard<mutex> lock(m_mutex);
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.userId == userId && it->second.meetingId == meetingId) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
            m_rtcFirstReceivedSsrcs.erase(it->first);
            m_rtcFirstForwardedSsrcs.erase(it->first);
#endif
            it = m_ssrcTable.erase(it);
        } else
            ++it;
    }
    auto addrIt = m_meetingAddrs.find(meetingId);
    if (addrIt != m_meetingAddrs.end()) {
        auto& v = addrIt->second;
        v.erase(remove_if(v.begin(), v.end(),
            [userId](const pair<int, sockaddr_in>& p) { return p.first == userId; }), v.end());
    }
    // 清理接收端状态
    auto rIt = m_receiverStates.find(meetingId);
    if (rIt != m_receiverStates.end()) {
        rIt->second.erase(userId);
    }

    // 清理订阅（注意：removeSubscriber 内部加锁，但 lock_guard 在此已持有 m_mutex）
    // 直接在锁内操作，避免死锁
    {
        auto mIt = m_subscriptions.find(meetingId);
        if (mIt != m_subscriptions.end()) {
            mIt->second.erase(userId);
            if (mIt->second.empty()) m_subscriptions.erase(mIt);
        }
        for (auto& mkv : m_subscriptions) {
            for (auto& skv : mkv.second) {
                skv.second.erase(userId);
            }
        }
    }
}

void UDPServer::clearMeeting(int meetingId) {
    lock_guard<mutex> lock(m_mutex);
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.meetingId == meetingId) {
#ifdef FEATURE_RTC_TEST_TELEMETRY
            m_rtcFirstReceivedSsrcs.erase(it->first);
            m_rtcFirstForwardedSsrcs.erase(it->first);
#endif
            it = m_ssrcTable.erase(it);
        } else
            ++it;
    }
    m_meetingAddrs.erase(meetingId);
    m_receiverStates.erase(meetingId);
    m_subscriptions.erase(meetingId);
}

void UDPServer::addMemberAddr(int userId, int meetingId, const sockaddr_in& addr) {
    lock_guard<mutex> lock(m_mutex);
    auto& v = m_meetingAddrs[meetingId];
    for (auto& m : v) {
        if (m.first == userId) { m.second = addr; return; }
    }
    v.push_back({userId, addr});
}

// ──── 订阅管理 ────

bool UDPServer::isSubscribed(int meetingId, int subscriberId, int publisherId) const
{
    auto mIt = m_subscriptions.find(meetingId);
    if (mIt == m_subscriptions.end()) return true;     // 该会议无订阅条目 → 允许全部
    auto sIt = mIt->second.find(subscriberId);
    if (sIt == mIt->second.end()) return true;          // 订阅者无条目 → 允许全部
    return sIt->second.count(publisherId) > 0;
}

void UDPServer::updateSubscription(int meetingId, int subscriberId,
                                    const set<int>& publisherIds)
{
    lock_guard<mutex> lock(m_mutex);
    if (publisherIds.empty()) {
        auto mIt = m_subscriptions.find(meetingId);
        if (mIt != m_subscriptions.end()) {
            mIt->second.erase(subscriberId);
            if (mIt->second.empty()) m_subscriptions.erase(mIt);
        }
    } else {
        m_subscriptions[meetingId][subscriberId] = publisherIds;
    }
}

void UDPServer::removeSubscriber(int meetingId, int subscriberId)
{
    lock_guard<mutex> lock(m_mutex);
    // 删除该订阅者的所有订阅
    auto mIt = m_subscriptions.find(meetingId);
    if (mIt != m_subscriptions.end()) {
        mIt->second.erase(subscriberId);
        if (mIt->second.empty()) m_subscriptions.erase(mIt);
    }
    // 从其他订阅者的列表中删除该用户
    for (auto& mkv : m_subscriptions) {
        for (auto& skv : mkv.second) {
            skv.second.erase(subscriberId);
        }
    }
}
