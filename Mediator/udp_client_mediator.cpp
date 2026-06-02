#include "udp_client_mediator.h"
#include "../Net/udp_client.h"
#include "../Net/rtcp_manager.h"
#include "../tracelog.h"
#include <QDebug>
#include <QDateTime>

UdpClientMediator::UdpClientMediator()
{
    m_INet = new UdpClient(this);
    m_pUdpClient = static_cast<UdpClient*>(m_INet);
}

UdpClientMediator::~UdpClientMediator() { closeNet(); }

unsigned short UdpClientMediator::localPort() const {
    return m_pUdpClient ? m_pUdpClient->localPort() : 0;
}

void UdpClientMediator::setServerAddr(const char* ip, unsigned short port) {
    if (m_pUdpClient) m_pUdpClient->setServerAddr(ip, port);
}

bool UdpClientMediator::openNet() {
    return m_INet->initNet();
}

void UdpClientMediator::closeNet() {
    m_INet->uninitNet();
}

// ---- RTP 头字段提取（大端序）----
unsigned int UdpClientMediator::readRtpSsrc(const unsigned char* data, int len) {
    if (len < 12) return 0;
    return (static_cast<unsigned int>(data[8]) << 24)
         | (static_cast<unsigned int>(data[9]) << 16)
         | (static_cast<unsigned int>(data[10]) << 8)
         | data[11];
}
unsigned int UdpClientMediator::readRtpTs(const unsigned char* data, int len) {
    if (len < 8) return 0;
    return (static_cast<unsigned int>(data[4]) << 24)
         | (static_cast<unsigned int>(data[5]) << 16)
         | (static_cast<unsigned int>(data[6]) << 8)
         | data[7];
}
unsigned short UdpClientMediator::readRtpSeq(const unsigned char* data, int len) {
    if (len < 4) return 0;
    return (static_cast<unsigned short>(data[2]) << 8) | data[3];
}
unsigned char UdpClientMediator::readRtpPt(const unsigned char* data, int len) {
    if (len < 2) return 0;
    return data[1] & 0x7F;
}
bool UdpClientMediator::isRtcpPacket(const unsigned char* data, int len) {
    if (len < 2) return false;
    unsigned char pt = data[1] & 0x7F;
    // RTCP PT range: 200-204
    return (pt >= 200 && pt <= 204);
}

// 发送 RTP 包（UDP sendto，非阻塞，直接发送）
bool UdpClientMediator::sendData(char* data, int len, long to) {
    bool ok = m_INet->sendData(data, len, to);

    // RTCP 统计：记录发送（仅 RTP 包，不记录 RTCP 包自己）
    if (ok && m_pRtcpManager && len >= 12 && !isRtcpPacket(reinterpret_cast<const unsigned char*>(data), len)) {
        unsigned int ssrc = readRtpSsrc(reinterpret_cast<const unsigned char*>(data), len);
        unsigned int ts   = readRtpTs(reinterpret_cast<const unsigned char*>(data), len);
        if (ssrc > 0) {
            m_pRtcpManager->onRtpSent(ssrc, len, ts);
        }
    }
    return ok;
}

// 获取当前毫秒时间戳（CLOCK_MONOTONIC，跨平台近似）
static unsigned int recvTimeMs()
{
    // Windows 兼容：使用 QDateTime（ms 精度足矣）
    return static_cast<unsigned int>(QDateTime::currentMSecsSinceEpoch() & 0xFFFFFFFF);
}

// 收到原始 UDP 数据：RTP 解包 → 按 PT 路由到回调
void UdpClientMediator::transmitData(char* data, int len, long from) {
    Q_UNUSED(from);

    if (len < 12) return;

    const unsigned char* raw = reinterpret_cast<const unsigned char*>(data);
    unsigned int nowMs = recvTimeMs();

    // RTCP 包 → 交给 RtcpManager 处理
    if (isRtcpPacket(raw, len)) {
        if (m_pRtcpManager) {
            m_pRtcpManager->processRTCP(raw, len, nowMs);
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
            m_pRtcpManager->onRtpReceived(ssrc, seq, len, ts, nowMs, pt);
        }
    }

    if (pkt.payload.isEmpty()) return;  // FU-A 分片尚未收齐

    static int recvCount = 0;
    if (++recvCount <= 5 || recvCount % 100 == 0)
        TRACE("UDP_RECV #%d ssrc=%u pt=%d payload=%d", recvCount, pkt.ssrc, pkt.pt, pkt.payload.size());

    auto it = m_ssrcMap.find(pkt.ssrc);
    if (it == m_ssrcMap.end()) {
        if (recvCount <= 5)
            TRACE("UDP_RECV ssrc=%u NOT FOUND in ssrcMap (size=%d)", pkt.ssrc, (int)m_ssrcMap.size());
        return;  // 未注册的 SSRC，丢弃
    }

    // 反算采集时间戳 ms（发送端统一用 captureMs*rate 生成 RTP ts）
    unsigned int rtpTs = pkt.timestamp;
    qint64 captureMs = 0;
    if (pkt.pt == PT_OPUS)
        captureMs = rtpTs / 48;        // 48000Hz 时钟
    else if (pkt.pt == PT_H264 || pkt.pt == PT_SCREEN)
        captureMs = rtpTs / 90;        // 90000Hz 时钟

    if (pkt.pt == PT_OPUS && it->second.onAudio) {
        it->second.onAudio(pkt.ssrc, pkt.payload, captureMs);
    } else if ((pkt.pt == PT_H264 || pkt.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.ssrc, pkt.payload, captureMs);
    }
}

void UdpClientMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb) {
    m_ssrcMap[ssrc] = {audioCb, videoCb};
}

void UdpClientMediator::unregisterSsrc(unsigned int ssrc) {
    m_ssrcMap.erase(ssrc);
    m_packeter.cleanSsrc(ssrc);
}
