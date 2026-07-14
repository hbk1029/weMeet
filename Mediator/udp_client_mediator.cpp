#include "udp_client_mediator.h"
#include "../network/udp_client.h"
#include "../network/rtcp_manager.h"
#include "../network/rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <chrono>

// ── 工具函数 ──────────────────────────────────────────────────

static unsigned int nowMs()
{
    using namespace std::chrono;
    auto now = steady_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count();
    return static_cast<unsigned int>(ms);
}

static qint64 toCaptureMs(unsigned char pt, unsigned int rtpTs)
{
    if (pt == PT_OPUS)
        return rtpTs / 48;
    if (pt == PT_H264 || pt == PT_SCREEN)
        return rtpTs / 90;
    return 0;
}

// ── 构造/析构 ────────────────────────────────────────────────

UDPClientMediator::UDPClientMediator()
{
    m_pNet = std::make_unique<UDPClient>(this);
}

UDPClientMediator::~UDPClientMediator() { closeNet(); }

// ── 地址 ──────────────────────────────────────────────────────

unsigned short UDPClientMediator::localPort() const {
    auto* udp = static_cast<UDPClient*>(m_pNet.get());
    return udp ? udp->localPort() : 0;
}

void UDPClientMediator::setServerAddr(const char* ip, unsigned short port) {
    auto* udp = static_cast<UDPClient*>(m_pNet.get());
    if (udp) udp->setServerAddr(ip, port);
}

// ── 生命周期 ─────────────────────────────────────────────────

bool UDPClientMediator::openNet() {
    return m_pNet->initNet();
}

void UDPClientMediator::closeNet() {
    m_pNet->uninitNet();
    clearPending();
}

// ── 发送 ─────────────────────────────────────────────────────

bool UDPClientMediator::sendData(const char* data, int len) {
    bool ok = m_pNet->sendData(data, len);

    const auto* raw = reinterpret_cast<const unsigned char*>(data);
    if (ok && m_pRtcpManager && len >= 12 && !RtpPacketer::isRtcp(raw, len)) {
        RtpHeader hdr = RtpPacketer::readHeader(raw, len);
        if (hdr.ssrc > 0)
            m_pRtcpManager->recordSent(hdr.ssrc, len, hdr.timestamp);
    }
    return ok;
}

// ── 接收：收包线程 → 主线程 ──────────────────────────────────

void UDPClientMediator::transmitData(const char* data, int len) {
    if (len < 12) return;
    unsigned int ts = nowMs();
    QMetaObject::invokeMethod(this, "processPacket", Qt::QueuedConnection,
                              Q_ARG(QByteArray, QByteArray(data, len)),
                              Q_ARG(uint, ts));
}

// ── 接收管线（主线程）─────────────────────────────────────────
//
//  RTCP? → handleRtcp
//  RTP:    readHeader → recordRecv → checkLoss → unpack → route

void UDPClientMediator::processPacket(QByteArray data, uint recvMs) {
    const unsigned char* raw = reinterpret_cast<const unsigned char*>(data.constData());
    int len = data.size();

    if (RtpPacketer::isRtcp(raw, len)) {
        handleRtcp(raw, len, recvMs);
        return;
    }

    RtpHeader hdr = RtpPacketer::readHeader(raw, len);
    recordRecv(hdr, len, recvMs);
    checkLoss(hdr);

    RtpPacket pkt = RtpPacketer::unpack(raw, len, m_fuABuffers);
    if (pkt.payload.isEmpty()) return;

    ++m_recvCount;
    route(pkt, toCaptureMs(pkt.header.pt, pkt.header.timestamp), recvMs);
}

// ── 管线步骤 ─────────────────────────────────────────────────

void UDPClientMediator::handleRtcp(const unsigned char* raw, int len, uint recvMs) {
    if (m_pRtcpManager)
        m_pRtcpManager->processRtcpPacket(raw, len, recvMs);
}

void UDPClientMediator::recordRecv(const RtpHeader& hdr, int len, uint recvMs) {
    if (m_pRtcpManager && hdr.ssrc > 0)
        m_pRtcpManager->recordReceived(hdr.ssrc, hdr.seq, len, hdr.timestamp, recvMs, hdr.pt);
}

void UDPClientMediator::checkLoss(const RtpHeader& hdr) {
    if (m_pRtpRetrans && hdr.ssrc > 0 && hdr.pt != PT_OPUS)
        m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
}

void UDPClientMediator::route(const RtpPacket& pkt, qint64 captureMs, uint recvMs) {
    auto it = m_ssrcMap.find(pkt.header.ssrc);
    if (it == m_ssrcMap.end()) {
        auto& q = m_pendingPackets[pkt.header.ssrc];
        if (q.size() < MAX_PENDING_PER_SSRC && m_pendingTotal < MAX_PENDING_TOTAL) {
            q.push_back({pkt.payload, pkt.header.pt, pkt.header.seq, captureMs, recvMs});
            ++m_pendingTotal;
            if (m_recvCount <= 5)
                TRACE("UDP_RECV ssrc=%u pt=%d buffered (q=%zu/total=%zu)",
                      pkt.header.ssrc, pkt.header.pt, q.size(), m_pendingTotal);
        }
        return;
    }

    if (pkt.header.pt == PT_OPUS && it->second.onAudio)
        it->second.onAudio(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
    else if ((pkt.header.pt == PT_H264 || pkt.header.pt == PT_SCREEN) && it->second.onVideo)
        it->second.onVideo(pkt.header.ssrc, pkt.payload, captureMs, pkt.header.seq);
}

// ── SSRC 管理 ─────────────────────────────────────────────────

void UDPClientMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback) {
    m_ssrcMap[ssrc] = {audioCallback, videoCallback};
    popPending(ssrc, audioCallback);
    timeoutPending();
}

void UDPClientMediator::removeSsrc(unsigned int ssrc) {
    m_ssrcMap.erase(ssrc);
    m_fuABuffers.erase(ssrc);
    dropPending(ssrc);
}

void UDPClientMediator::clearSsrcs() {
    m_ssrcMap.clear();
    m_fuABuffers.clear();
    clearPending();
}

// ── 早到包管理 ────────────────────────────────────────────────

void UDPClientMediator::popPending(unsigned int ssrc, const RtpCallback& audioCallback) {
    auto it = m_pendingPackets.find(ssrc);
    if (it == m_pendingPackets.end()) return;

    int n = 0;
    for (auto& p : it->second) {
        if (p.pt == PT_OPUS && audioCallback) {
            audioCallback(ssrc, p.payload, p.captureMs, p.seq);
            ++n;
        }
    }
    if (n > 0)
        TRACE("UDP_RECV ssrc=%u replayed %d audio packets (video skipped)", ssrc, n);
    m_pendingTotal -= it->second.size();
    m_pendingPackets.erase(it);
}

void UDPClientMediator::timeoutPending() {
    unsigned int ts = nowMs();
    auto it = m_pendingPackets.begin();
    while (it != m_pendingPackets.end()) {
        while (!it->second.empty() && ts - it->second.front().recvTimeMs > PENDING_TIMEOUT_MS) {
            it->second.pop_front();
            --m_pendingTotal;
        }
        if (it->second.empty())
            it = m_pendingPackets.erase(it);
        else
            ++it;
    }
}

void UDPClientMediator::dropPending(unsigned int ssrc) {
    auto it = m_pendingPackets.find(ssrc);
    if (it != m_pendingPackets.end()) {
        m_pendingTotal -= it->second.size();
        m_pendingPackets.erase(it);
    }
}

void UDPClientMediator::clearPending() {
    m_pendingPackets.clear();
    m_pendingTotal = 0;
}
