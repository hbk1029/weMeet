#include "rtp_packeter.h"
#include <cstring>
#include <QtEndian>

namespace {
    constexpr unsigned char FU_A_TYPE = 28;

    void writeRtpHeader(unsigned char* buf, bool marker, unsigned char pt,
                        unsigned short seq, unsigned int timestamp, unsigned int ssrc)
    {
#ifdef FEATURE_RTC_REORDER_BUFFER
        buf[0] = 0x80;
        buf[1] = (marker ? 0x80 : 0x00) | (pt & 0x7F);
#else
        buf[0] = 0x80 | (marker ? 0x01 : 0x00);
        buf[1] = pt & 0x7F;
#endif
        qToBigEndian(seq, buf + 2);
        qToBigEndian(timestamp, buf + 4);
        qToBigEndian(ssrc, buf + 8);
    }

}

RtpHeader RtpPacketer::readHeader(const unsigned char* data, int len)
{
    RtpHeader hdr{};
    if (!data || len < RTP_HEADER_SIZE) return hdr;

#ifdef FEATURE_RTC_REORDER_BUFFER
    hdr.marker    = (data[1] & 0x80) != 0;
#else
    hdr.marker    = (data[0] & 0x01) != 0;
#endif
    hdr.pt        = data[1] & 0x7F;
    hdr.seq       = qFromBigEndian<quint16>(data + 2);
    hdr.timestamp = qFromBigEndian<quint32>(data + 4);
    hdr.ssrc      = qFromBigEndian<quint32>(data + 8);
    return hdr;
}

QList<QByteArray> RtpPacketer::pack(
    const unsigned char* payload, int payloadLen,
    unsigned char pt,
    unsigned short& seq, unsigned int timestamp,
    unsigned int ssrc,
    unsigned short mtu)
{
    QList<QByteArray> packets;
    if (!payload || payloadLen <= 0) return packets;

    // Opus音频 或 小H.264帧：单包发送
    if (pt == PT_OPUS || payloadLen <= static_cast<int>(mtu - RTP_HEADER_SIZE)) {
        QByteArray pkt(RTP_HEADER_SIZE + payloadLen, Qt::Uninitialized);
        writeRtpHeader(reinterpret_cast<unsigned char*>(pkt.data()),
                       true, pt, seq++, timestamp, ssrc);
        memcpy(pkt.data() + RTP_HEADER_SIZE, payload, payloadLen);
        packets.append(pkt);
        return packets;
    }

    // H.264 FU-A 分片
    unsigned char naluHeader = payload[0];
    // FU indicator: F=0, NRI保留, Type=28(FU-A)
    unsigned char fuIndicator = 0x1C | (naluHeader & 0x60);
    const unsigned char* naluData = payload + 1;
    int naluDataLen = payloadLen - 1;
    int maxFuPayload = mtu - RTP_HEADER_SIZE - 2; // 每个FU-A分片额外2字节头

    bool first = true;
    while (naluDataLen > 0) {
        int chunk = qMin(naluDataLen, maxFuPayload);
        bool last = (chunk == naluDataLen);

        QByteArray pkt(RTP_HEADER_SIZE + 2 + chunk, Qt::Uninitialized);
        unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());
        writeRtpHeader(buf, last, pt, seq++, timestamp, ssrc);

        // FU indicator
        buf[RTP_HEADER_SIZE] = fuIndicator;
        // FU header: S(1bit) E(1bit) R(1bit) Type(5bit)
        buf[RTP_HEADER_SIZE + 1] = (first ? 0x80 : 0x00)
                         | (last  ? 0x40 : 0x00)
                         | (naluHeader & 0x1F);

        memcpy(buf + RTP_HEADER_SIZE + 2, naluData, chunk);

        packets.append(pkt);
        naluData += chunk;
        naluDataLen -= chunk;
        first = false;
    }
    return packets;
}

RtpPacket RtpPacketer::unpack(const unsigned char* data, int len,
                                std::map<unsigned int, FuABuffer>& fuABuffers)
{
    RtpPacket result;
    result.payload.clear();

    if (!data || len < RTP_HEADER_SIZE) return result;

    RtpHeader hdr = readHeader(data, len);

    const unsigned char* pay = data + RTP_HEADER_SIZE;
    int payLen = len - RTP_HEADER_SIZE;

    // 单包NALU（非FU-A）：直接取payload
    if (payLen > 0 && (pay[0] & 0x1F) != FU_A_TYPE) {
        result.header  = hdr;
        result.payload = QByteArray(reinterpret_cast<const char*>(pay), payLen);
        return result;
    }

    // FU-A 分片重组
    if (payLen < 2) return result; // 至少需要 FU indicator + FU header

    unsigned char sBit     = pay[1] & 0x80; // Start bit
    unsigned char eBit     = pay[1] & 0x40; // End bit
    unsigned char naluType = pay[1] & 0x1F; // NALU 类型 (低5位)

    FuABuffer& buf = fuABuffers[hdr.ssrc];

#ifdef FEATURE_RTC_REORDER_BUFFER
    FuAFrameBuffer& frame = buf.frames[hdr.timestamp];
    if (sBit) {
        // A second start with a different sequence for the same timestamp is
        // a new access unit; do not mix its fragments with the abandoned one.
        if (frame.hasStart && frame.startSeq != hdr.seq)
            frame = FuAFrameBuffer{};
        frame.hasStart = true;
        frame.startSeq = hdr.seq;
        frame.naluHeader = static_cast<char>((pay[0] & 0x60) | naluType);
    }
    frame.fragments[hdr.seq] = QByteArray(
        reinterpret_cast<const char*>(pay + 2), payLen - 2);
    if (eBit) {
        frame.hasEnd = true;
        frame.endSeq = hdr.seq;
        frame.endHeader = hdr;
    }

    if (frame.hasStart && frame.hasEnd) {
        const unsigned int fragmentCount =
            static_cast<unsigned short>(frame.endSeq - frame.startSeq) + 1U;
        // A normal encoded frame is far below this bound. Reject an invalid
        // or cross-wrap range without growing the assembly indefinitely.
        if (fragmentCount > 4096U) {
            buf.frames.erase(hdr.timestamp);
            return result;
        }
        QByteArray full(1, frame.naluHeader);
        for (unsigned int offset = 0; offset < fragmentCount; ++offset) {
            const unsigned short sequence = static_cast<unsigned short>(
                frame.startSeq + static_cast<unsigned short>(offset));
            auto fragment = frame.fragments.find(sequence);
            if (fragment == frame.fragments.end()) return result;
            full.append(fragment->second);
        }
        // A retransmitted old frame can become complete after newer frames
        // have already reached the decoder. Feeding it out of presentation
        // order corrupts the decoder reference chain, so discard it here.
        if (buf.hasLastDeliveredTimestamp
                && static_cast<qint32>(hdr.timestamp
                   - buf.lastDeliveredTimestamp) <= 0) {
            buf.frames.erase(hdr.timestamp);
            return result;
        }
        result.header = frame.endHeader;
        result.payload = full;
        buf.hasLastDeliveredTimestamp = true;
        buf.lastDeliveredTimestamp = hdr.timestamp;
        buf.frames.erase(hdr.timestamp);
        for (auto it = buf.frames.begin(); it != buf.frames.end();) {
            if (static_cast<qint32>(it->first
                    - buf.lastDeliveredTimestamp) <= 0)
                it = buf.frames.erase(it);
            else
                ++it;
        }
        return result;
    }

    // Retain only a small bounded recovery window per SSRC. RTP timestamps
    // increase monotonically for the supported 10-minute run (no wrap).
    while (buf.frames.size() > 8)
        buf.frames.erase(buf.frames.begin());
    return result;
#else

    if (sBit) {
        // 起始分片：清空旧缓冲，重建 NALU 头
        buf.fragments.clear();
        char reconstructedNalu = static_cast<char>((pay[0] & 0x60) | naluType);
        buf.fragments.append(QByteArray(1, reconstructedNalu));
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

        result.header  = hdr;
        result.payload = full;
        return result;
    }

    return result;
#endif
}
