#include "udp_client_mediator.h"
#include "../Net/udp_client.h"
#include "../tracelog.h"
#include <QDebug>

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

// 发送 RTP 包（UDP sendto，非阻塞，直接发送）
bool UdpClientMediator::sendData(char* data, int len, long to) {
    return m_INet->sendData(data, len, to);
}

// 收到原始 UDP 数据：RTP 解包 → 按 PT 路由到回调
void UdpClientMediator::transmitData(char* data, int len, long from) {
    Q_UNUSED(from);
    RtpPacket pkt = m_packeter.unpack(reinterpret_cast<const uint8_t*>(data), len);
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

    if (pkt.pt == PT_OPUS && it->second.onAudio) {
        it->second.onAudio(pkt.ssrc, pkt.payload);
    } else if ((pkt.pt == PT_H264 || pkt.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.ssrc, pkt.payload);
    }
}

void UdpClientMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb) {
    m_ssrcMap[ssrc] = {audioCb, videoCb};
}

void UdpClientMediator::unregisterSsrc(unsigned int ssrc) {
    m_ssrcMap.erase(ssrc);
    m_packeter.cleanSsrc(ssrc);
}
