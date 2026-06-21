#include "UDPClientMediator.h"
#include "../Net/UDPClient.h"
#include "../Net/rtcp_manager.h"
#include "../Net/rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <chrono>

UDPClientMediator::UDPClientMediator()
{
    m_INet = std::make_unique<UDPClient>(this);
    m_pUDPClient = static_cast<UDPClient*>(m_INet.get());
}

UDPClientMediator::~UDPClientMediator() { closeNet(); }

unsigned short UDPClientMediator::localPort() const {
    return m_pUDPClient ? m_pUDPClient->localPort() : 0;
}

void UDPClientMediator::setServerAddr(const char* ip, unsigned short port) {
    if (m_pUDPClient) m_pUDPClient->setServerAddr(ip, port);
}

bool UDPClientMediator::openNet() {
    return m_INet->initNet();
}

void UDPClientMediator::closeNet() {
    m_INet->uninitNet();
    m_pendingPackets.clear();
    m_pendingTotal = 0;
}

// 发送 RTP 包（UDP sendto，非阻塞，直接发送）
bool UDPClientMediator::sendData(const char* data, int len, long to) {
    bool ok = m_INet->sendData(data, len, to);

    // RTCP 统计：记录发送（仅 RTP 包，不记录 RTCP 包自己）
    if (ok && m_pRtcpManager && len >= 12 && !isRtcpPacket(reinterpret_cast<const unsigned char*>(data), len)) {
        unsigned int ssrc = readRtpSsrc(reinterpret_cast<const unsigned char*>(data), len);
        unsigned int ts   = readRtpTs(reinterpret_cast<const unsigned char*>(data), len);
        if (ssrc > 0) {
            m_pRtcpManager->recordSent(ssrc, len, ts);
        }
    }
    return ok;
}

// 获取当前毫秒时间戳（单调时钟，与 RtcpManager::nowMs 同源，确保跨函数时间差计算一致）
static unsigned int recvTimeMs()
{
    using namespace std::chrono;
    auto now = steady_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count();
    return static_cast<unsigned int>(ms);
}

// 收到原始 UDP 数据：RTP 解包 → 按 PT 路由到回调
void UDPClientMediator::transmitData(const char* data, int len, long from) {
    Q_UNUSED(from);

    if (len < 12) return;

    const unsigned char* raw = reinterpret_cast<const unsigned char*>(data);
    unsigned int nowMs = recvTimeMs();

    // RTCP 包 → 交给 RtcpManager 处理
    if (isRtcpPacket(raw, len)) {
        if (m_pRtcpManager) {
            m_pRtcpManager->handleRtcp(raw, len, nowMs);
        }
        return;
    }

    // RTP 解包 → 按 PT 路由
    RtpPacket pkt = m_packeter.unpack(raw, len);

    // 接收端统计（无论分片是否收齐，都记录原始包的序号/大小）
    if (m_pRtcpManager) {
        unsigned int ssrc = readRtpSsrc(raw, len);
        unsigned short seq = readRtpSeq(raw, len);
        unsigned int ts = readRtpTs(raw, len);
        unsigned char pt = readRtpPt(raw, len);
        if (ssrc > 0) {
            m_pRtcpManager->recordReceived(ssrc, seq, len, ts, nowMs, pt);
        }
    }

    // 视频丢包检测：检测到丢包 → 向发送端请求 IDR（比 NACK 碎片重传更可靠）
    if (m_pRtpRetrans && m_lossCallback) {
        unsigned int ssrc = readRtpSsrc(raw, len);
        unsigned char pt = readRtpPt(raw, len);
        unsigned short seq = readRtpSeq(raw, len);
        unsigned short firstLost = 0, count = 0;
        if (ssrc > 0 && pt != PT_OPUS
            && m_pRtpRetrans->checkLoss(ssrc, seq, firstLost, count)) {
            m_lossCallback(ssrc, firstLost, count);
        }
    }

    if (pkt.payload.isEmpty()) return;  // FU-A 分片尚未收齐

    // 反算采集时间戳 ms（发送端统一用 captureMs*rate 生成 RTP ts）
    unsigned int rtpTs = pkt.timestamp;
    qint64 captureMs = 0;
    if (pkt.pt == PT_OPUS)
        captureMs = rtpTs / 48;        // 48000Hz 时钟
    else if (pkt.pt == PT_H264 || pkt.pt == PT_SCREEN)
        captureMs = rtpTs / 90;        // 90000Hz 时钟

    ++m_recvCount;

    auto it = m_ssrcMap.find(pkt.ssrc);
    if (it == m_ssrcMap.end()) {
        // SSRC 未注册：缓冲等待（修复 B 加入时 UDP 包先于 TCP MEMBER_INFO 到达的竞态）
        auto& q = m_pendingPackets[pkt.ssrc];
        if ((int)q.size() < kMaxPendingPerSsrc && m_pendingTotal < kMaxPendingTotal) {
            q.push_back({pkt.payload, pkt.pt, pkt.seq, captureMs, nowMs});
            ++m_pendingTotal;
            if (m_recvCount <= 5)
                TRACE("UDP_RECV ssrc=%u pt=%d buffered (q=%d/total=%d)", pkt.ssrc, pkt.pt, (int)q.size(), m_pendingTotal);
        }
        return;
    }

    if (pkt.pt == PT_OPUS && it->second.onAudio) {
        it->second.onAudio(pkt.ssrc, pkt.payload, captureMs, pkt.seq);
    } else if ((pkt.pt == PT_H264 || pkt.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.ssrc, pkt.payload, captureMs, pkt.seq);
    }
}

void UDPClientMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb) {
    m_ssrcMap[ssrc] = {audioCb, videoCb};

    // 重放该 SSRC 的早期缓冲包（仅音频，视频解码器需要 I 帧起手）
    auto pit = m_pendingPackets.find(ssrc);
    if (pit != m_pendingPackets.end()) {
        int replayed = 0;
        for (auto& p : pit->second) {
            if (p.pt == PT_OPUS && audioCb) {
                audioCb(ssrc, p.payload, p.captureMs, p.seq);
                ++replayed;
            }
            // 视频包不重放：解码器需 I 帧初始化，slot_reset + IDR 请求会提供
        }
        if (replayed > 0)
            TRACE("UDP_RECV ssrc=%u replayed %d audio packets (video skipped)", ssrc, replayed);
        m_pendingTotal -= pit->second.size();
        m_pendingPackets.erase(pit);
    }

    // 定期清理超时的待处理包（每注册一个新 SSRC 时顺便做）
    unsigned int nowMs = recvTimeMs();
    auto qit = m_pendingPackets.begin();
    while (qit != m_pendingPackets.end()) {
        while (!qit->second.empty() && nowMs - qit->second.front().recvTimeMs > kPendingTimeoutMs) {
            qit->second.pop_front();
            --m_pendingTotal;
        }
        if (qit->second.empty())
            qit = m_pendingPackets.erase(qit);
        else
            ++qit;
    }
}

void UDPClientMediator::unregisterSsrc(unsigned int ssrc) {
    m_ssrcMap.erase(ssrc);
    m_packeter.cleanSsrc(ssrc);
    // 清理该 SSRC 的待处理缓冲
    auto pit = m_pendingPackets.find(ssrc);
    if (pit != m_pendingPackets.end()) {
        m_pendingTotal -= pit->second.size();
        m_pendingPackets.erase(pit);
    }
}
