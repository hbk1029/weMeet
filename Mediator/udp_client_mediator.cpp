#include "udp_client_mediator.h"
#include "../network/udp_client.h"
#include "../network/rtcp_manager.h"
#include "../network/rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <chrono>

UDPClientMediator::UDPClientMediator()
{
    m_pNet = std::make_unique<UDPClient>(this);
}

UDPClientMediator::~UDPClientMediator() { closeNet(); }

unsigned short UDPClientMediator::localPort() const {
    auto* udp = static_cast<UDPClient*>(m_pNet.get());
    return udp ? udp->localPort() : 0;
}

void UDPClientMediator::setServerAddr(const char* ip, unsigned short port) {
    auto* udp = static_cast<UDPClient*>(m_pNet.get());
    if (udp) udp->setServerAddr(ip, port);
}

bool UDPClientMediator::openNet() {
    return m_pNet->initNet();
}

void UDPClientMediator::closeNet() {
    m_pNet->uninitNet();
    m_pendingPackets.clear();
    m_pendingTotal = 0;
}

// 发送 RTP 包（UDP sendto，非阻塞，直接发送）
bool UDPClientMediator::sendData(const char* data, int len) {
    bool ok = m_pNet->sendData(data, len);

    // RTCP 统计：记录发送（仅 RTP 包，不记录 RTCP 包自己）
    const auto* raw = reinterpret_cast<const unsigned char*>(data);
    if (ok && m_pRtcpManager && len >= 12 && !RtpPacketer::isRtcp(raw, len)) {
        RtpHeader hdr = RtpPacketer::readHeader(raw, len);
        if (hdr.ssrc > 0) {
            m_pRtcpManager->recordSent(hdr.ssrc, len, hdr.timestamp);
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

// === 跨线程安全设计 ===
// 收包线程：仅拷贝 + 排队，不碰任何业务状态
// 主线程：  处理全部 RTP/RTCP 逻辑。两个线程之间只有 Qt 事件队列传递数据，零共享状态、零锁。
//
// 收包线程 (transmitData)           主线程 (processPacket)
// ─────────────────────            ──────────────────────────
// recvfrom → 拷贝数据 →              解包 → 统计 → 丢包检测
// invokeMethod(排队) ──────→           → 按 SSRC 路由回调
// 立即返回                             → 音频/视频解码排队

void UDPClientMediator::transmitData(const char* data, int len) {
    if (len < 12) return;

    // 收包线程捕获到达时刻（RTCP 抖动计算需要尽量靠近 recvfrom）
    unsigned int nowMs = recvTimeMs();

    // 拷贝数据 + 排队到主线程。主线程处理所有业务逻辑
    QMetaObject::invokeMethod(this, "processPacket", Qt::QueuedConnection,
                              Q_ARG(QByteArray, QByteArray(data, len)),
                              Q_ARG(uint, nowMs));
}

void UDPClientMediator::processPacket(QByteArray data, uint recvMs) {
    const unsigned char* raw = reinterpret_cast<const unsigned char*>(data.constData());
    int len = data.size();

    // RTCP 包 → 交给 RtcpManager 处理
    if (RtpPacketer::isRtcp(raw, len)) {
        if (m_pRtcpManager) {
            m_pRtcpManager->processRtcpPacket(raw, len, recvMs);
        }
        return;
    }

    // 一次解析 RTP 包头（统计和丢包检测共用，后续 unpack 内部也会复用）
    RtpHeader hdr = RtpPacketer::readHeader(raw, len);

    // 接收端统计
    if (m_pRtcpManager && hdr.ssrc > 0) {
        m_pRtcpManager->recordReceived(hdr.ssrc, hdr.seq, len, hdr.timestamp, recvMs, hdr.pt);
    }

    // 视频丢包检测 + NACK 重传 + IDR 升级（RtpRetrans 自闭环）
    // ⚠️ 暂时禁用：FU-A 分片场景下 16-bit 序列号频繁回绕导致误报洪水，
    // 触发发送端主线程 NACK_RESEND 风暴，拖死采集帧率。
    // TODO: 修复 seq 回绕检测后再启用
    // if (m_pRtpRetrans && hdr.ssrc > 0 && hdr.pt != PT_OPUS) {
    //     m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
    // }

    // RTP 解包 → 按 PT 路由
    RtpPacket pkt = RtpPacketer::unpack(raw, len, m_fuABuffers);

    if (pkt.payload.isEmpty()) return;  // FU-A 分片尚未收齐

    // 反算采集时间戳 ms（发送端统一用 captureMs*rate 生成 RTP ts）
    unsigned int rtpTs = pkt.header.timestamp;
    qint64 captureMs = 0;
    if (pkt.header.pt == PT_OPUS)
        captureMs = rtpTs / 48;        // 48000Hz 时钟
    else if (pkt.header.pt == PT_H264 || pkt.header.pt == PT_SCREEN)
        captureMs = rtpTs / 90;        // 90000Hz 时钟

    ++m_recvCount;

    auto it = m_ssrcMap.find(pkt.header.ssrc);
    if (it == m_ssrcMap.end()) {
        // SSRC 未注册：缓冲等待（B 加入时 UDP 包先于 TCP MEMBER_INFO 到达）
        auto& q = m_pendingPackets[pkt.header.ssrc];
        if (q.size() < MAX_PENDING_PER_SSRC && m_pendingTotal < MAX_PENDING_TOTAL) {
            q.push_back({pkt.payload, pkt.header.pt, pkt.header.seq, captureMs, recvMs});
            ++m_pendingTotal;
            if (m_recvCount <= 5)
                TRACE("UDP_RECV ssrc=%u pt=%d buffered (q=%zu/total=%zu)", pkt.header.ssrc, pkt.header.pt, q.size(), m_pendingTotal);
        }
        return;
    }

    if (pkt.header.pt == PT_OPUS && it->second.onAudio) {
        it->second.onAudio(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
    } else if ((pkt.header.pt == PT_H264 || pkt.header.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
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
        while (!qit->second.empty() && nowMs - qit->second.front().recvTimeMs > PENDING_TIMEOUT_MS) {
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
    m_fuABuffers.erase(ssrc);
    // 清理该 SSRC 的待处理缓冲
    auto pit = m_pendingPackets.find(ssrc);
    if (pit != m_pendingPackets.end()) {
        m_pendingTotal -= pit->second.size();
        m_pendingPackets.erase(pit);
    }
}

void UDPClientMediator::unregisterAllSsrcs()
{
    m_ssrcMap.clear();
    m_fuABuffers.clear();
    m_pendingPackets.clear();
    m_pendingTotal = 0;
}
