#pragma once
#include <QByteArray>
#include <QList>
#include <map>

// Payload Type 定义
enum RtpPT : unsigned char {
    PT_OPUS   = 96,
    PT_H264   = 97,
    PT_SCREEN = 98
};

// 解析后的 RTP 包头（不含载荷）
struct RtpHeader {
    bool     marker;
    unsigned char  pt;
    unsigned short seq;
    unsigned int timestamp;
    unsigned int ssrc;
};

// 一个 RTP 包（解包后返回）
struct RtpPacket {
    RtpHeader header;
    QByteArray payload;
};

// FU-A 分片重组缓冲（一个 SSRC 对应一个）。新路径按 RTP timestamp
// 暂存多个 access unit，使乱序包和 NACK 重传包能在完整后再交给解码器。
#ifdef FEATURE_RTC_REORDER_BUFFER
struct FuAFrameBuffer {
    bool hasStart = false;
    bool hasEnd = false;
    unsigned short startSeq = 0;
    unsigned short endSeq = 0;
    char naluHeader = 0;
    RtpHeader endHeader{};
    std::map<unsigned short, QByteArray> fragments;
};

struct FuABuffer {
    std::map<unsigned int, FuAFrameBuffer> frames;
    bool hasLastDeliveredTimestamp = false;
    unsigned int lastDeliveredTimestamp = 0;
};
#else
struct FuABuffer {
    QList<QByteArray> fragments;
};
#endif

// RTP 封包/解包 — 纯静态工具类
class RtpPacketer
{
public:
    //解析RTP包头
    static RtpHeader readHeader(const unsigned char* data, int len);

    //封包(H.264 > MTU 时FU-A分片)
    static QList<QByteArray> pack(
        const unsigned char* payload, int payloadLen,
        unsigned char pt,
        unsigned short& seq, unsigned int timestamp,
        unsigned int ssrc,
#ifdef FEATURE_RTC_REORDER_BUFFER
        unsigned short mtu = 1200);
#else
        unsigned short mtu = 1400);
#endif

    //解包(FU-A分片重组)
    static RtpPacket unpack(const unsigned char* data, int len,
                            std::map<unsigned int, FuABuffer>& fuABuffers);

    //RTP/RTCP判别：PT 200-204为RTCP
    static bool isRtcp(const unsigned char* data, int len) {
        return data && len >= 4 && (data[0] >> 6) == 2
                && data[1] >= 200 && data[1] <= 204;
    }

    RtpPacketer() = delete;

    static constexpr int RTP_HEADER_SIZE = 12;
};
