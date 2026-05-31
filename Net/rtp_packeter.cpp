#include "rtp_packeter.h"
#include <cstring>

static constexpr int RTP_HDR = 12;
static constexpr unsigned char FU_A_TYPE = 28;

void RtpPacketer::writeRtpHeader(unsigned char* buf, unsigned char pt, bool marker,
                                  unsigned short seq, unsigned int timestamp, unsigned int ssrc)
{
    // RTP 固定头 12 字节：V=2, P=0, X=0, CC=0
    buf[0] = 0x80 | (marker ? 0x01 : 0x00);
    buf[1] = pt & 0x7F;
    // 序号 (16-bit big-endian)
    buf[2] = (seq >> 8) & 0xFF;
    buf[3] = seq & 0xFF;
    // 时间戳 (32-bit big-endian)
    buf[4] = (timestamp >> 24) & 0xFF;
    buf[5] = (timestamp >> 16) & 0xFF;
    buf[6] = (timestamp >> 8) & 0xFF;
    buf[7] = timestamp & 0xFF;
    // SSRC (32-bit big-endian)
    buf[8]  = (ssrc >> 24) & 0xFF;
    buf[9]  = (ssrc >> 16) & 0xFF;
    buf[10] = (ssrc >> 8) & 0xFF;
    buf[11] = ssrc & 0xFF;
}

void RtpPacketer::readRtpHeader(const unsigned char* buf, unsigned char& pt, bool& marker,
                                 unsigned short& seq, unsigned int& timestamp, unsigned int& ssrc)
{
    marker    = (buf[0] & 0x01) != 0;
    pt        = buf[1] & 0x7F;
    seq       = (static_cast<unsigned short>(buf[2]) << 8) | buf[3];
    timestamp = (static_cast<unsigned int>(buf[4]) << 24)
              | (static_cast<unsigned int>(buf[5]) << 16)
              | (static_cast<unsigned int>(buf[6]) << 8)
              | buf[7];
    ssrc      = (static_cast<unsigned int>(buf[8]) << 24)
              | (static_cast<unsigned int>(buf[9]) << 16)
              | (static_cast<unsigned int>(buf[10]) << 8)
              | buf[11];
}

QList<QByteArray> RtpPacketer::pack(
    const unsigned char* payload, int payloadLen,
    unsigned int ssrc, unsigned char pt,
    unsigned short& seq, unsigned int timestamp,
    unsigned short mtu)
{
    QList<QByteArray> packets;
    if (!payload || payloadLen <= 0) return packets;

    // Opus音频 或 小H.264帧：单包发送
    if (pt == PT_OPUS || payloadLen <= static_cast<int>(mtu - RTP_HDR)) {
        QByteArray pkt(RTP_HDR + payloadLen, Qt::Uninitialized);
        writeRtpHeader(reinterpret_cast<unsigned char*>(pkt.data()),
                       pt, true, seq++, timestamp, ssrc);
        memcpy(pkt.data() + RTP_HDR, payload, payloadLen);
        packets.append(pkt);
        return packets;
    }

    // H.264 FU-A 分片
    unsigned char naluHeader = payload[0];
    // FU indicator: F=0, NRI保留, Type=28(FU-A)
    unsigned char fuIndicator = 0x1C | (naluHeader & 0x60);
    const unsigned char* naluData = payload + 1;
    int naluDataLen = payloadLen - 1;
    int maxFuPayload = mtu - RTP_HDR - 2; // 每个FU-A分片额外2字节头

    bool first = true;
    while (naluDataLen > 0) {
        int chunk = qMin(naluDataLen, maxFuPayload);
        bool last = (chunk == naluDataLen);

        QByteArray pkt(RTP_HDR + 2 + chunk, Qt::Uninitialized);
        unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());
        writeRtpHeader(buf, pt, last, seq++, timestamp, ssrc);

        // FU indicator
        buf[RTP_HDR] = fuIndicator;
        // FU header: S(1bit) E(1bit) R(1bit) Type(5bit)
        buf[RTP_HDR + 1] = (first ? 0x80 : 0x00)
                         | (last  ? 0x40 : 0x00)
                         | (naluHeader & 0x1F);

        memcpy(buf + RTP_HDR + 2, naluData, chunk);

        packets.append(pkt);
        naluData += chunk;
        naluDataLen -= chunk;
        first = false;
    }
    return packets;
}

RtpPacket RtpPacketer::unpack(const unsigned char* data, int len)
{
    RtpPacket result;
    result.payload.clear();

    if (!data || len < RTP_HDR) return result;

    unsigned char pt; bool marker; unsigned short seq; unsigned int ts; unsigned int ssrc;
    readRtpHeader(data, pt, marker, seq, ts, ssrc);

    const unsigned char* pay = data + RTP_HDR;
    int payLen = len - RTP_HDR;

    // 单包NALU（非FU-A）：直接取payload
    if (payLen > 0 && (pay[0] & 0x1F) != FU_A_TYPE) {
        result.ssrc      = ssrc;
        result.pt        = pt;
        result.seq       = seq;
        result.timestamp = ts;
        result.marker    = marker;
        result.payload   = QByteArray(reinterpret_cast<const char*>(pay), payLen);
        return result;
    }

    // FU-A 分片重组
    if (payLen < 2) return result; // 至少需要 FU indicator + FU header

    unsigned char sBit     = pay[1] & 0x80; // Start bit
    unsigned char eBit     = pay[1] & 0x40; // End bit
    unsigned char naluType = pay[1] & 0x1F; // NALU 类型 (低5位)

    FuABuffer& buf = m_fuABuffers[ssrc];

    if (sBit) {
        // 起始分片：清空旧缓冲，重建 NALU 头
        buf.fragments.clear();
        buf.startSeq = seq;
        unsigned char reconstructedNalu = (pay[0] & 0x60) | naluType;
        buf.fragments.append(QByteArray(1, reinterpret_cast<char>(reconstructedNalu)));
        buf.fragments.append(QByteArray(reinterpret_cast<const char*>(pay + 2), payLen - 2));
    } else if (!buf.fragments.isEmpty()) {
        // 中间/结束分片：仅当已有起始分片时才追加（防御乱序）
        buf.fragments.append(QByteArray(reinterpret_cast<const char*>(pay + 2), payLen - 2));
    }

    if (eBit && !buf.fragments.isEmpty()) {
        // 结束分片：拼接所有分片，返回完整帧
        QByteArray full;
        for (const auto& f : buf.fragments)
            full.append(f);
        buf.fragments.clear();

        result.ssrc      = ssrc;
        result.pt        = pt;
        result.seq       = seq;
        result.timestamp = ts;
        result.marker    = marker;
        result.payload   = full;
        return result;
    }

    return result;
}

void RtpPacketer::cleanSsrc(unsigned int ssrc)
{
    m_fuABuffers.erase(ssrc);
}
