#include "UDPClientMediator.h"
#include "../Net/UDPClient.h"
#include "../Net/rtcp_manager.h"
#include "../Net/rtp_retrans.h"
#include "../tracelog.h"
#include <QDebug>
#include <chrono>

UDPClientMediator::UDPClientMediator()
{
    m_INet = unique_ptr<UDPClient>(new UDPClient(this));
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
}

// 发送 RTP 包（UDP sendto，非阻塞，直接发送）
bool UDPClientMediator::sendData(char* data, int len, long to) {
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
void UDPClientMediator::transmitData(char* data, int len, long from) {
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

    if (++m_recvCount <= 5 || m_recvCount % 100 == 0)
        TRACE("UDP_RECV #%d ssrc=%u pt=%d payload=%d", m_recvCount, pkt.ssrc, pkt.pt, pkt.payload.size());

    auto it = m_ssrcMap.find(pkt.ssrc);
    if (it == m_ssrcMap.end()) {
        if (m_recvCount <= 5)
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
        it->second.onAudio(pkt.ssrc, pkt.payload, captureMs, pkt.seq);
    } else if ((pkt.pt == PT_H264 || pkt.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.ssrc, pkt.payload, captureMs, pkt.seq);
    }
}

void UDPClientMediator::registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb) {
    m_ssrcMap[ssrc] = {audioCb, videoCb};
}

void UDPClientMediator::unregisterSsrc(unsigned int ssrc) {
    m_ssrcMap.erase(ssrc);
    m_packeter.cleanSsrc(ssrc);
}
