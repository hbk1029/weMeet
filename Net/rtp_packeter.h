#pragma once
#include <QByteArray>
#include <QList>
#include <map>
using namespace std;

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

// FU-A 分片重组缓冲（一个 SSRC 对应一个）
struct FuABuffer {
    QList<QByteArray> fragments;
    unsigned short startSeq = 0;
};

// RTP 封包/解包 — 纯静态工具类
class RtpPacketer
{
public:
    // 一次解析 RTP 包头全部字段（大小端转换在此统一处理）
    static RtpHeader readHeader(const unsigned char* data, int len);

    // 封包：编码负载 → RTP 包列表（H.264 > MTU 时 FU-A 分片）
    static QList<QByteArray> pack(
        const unsigned char* payload, int payloadLen,
        unsigned char pt,
        unsigned short& seq, unsigned int timestamp,
        unsigned int ssrc,
        unsigned short mtu = 1400);

    // 解包：原始 UDP 数据 → 完整编码帧（FU-A 分片由调用方的 fuABuffers 重组）
    static RtpPacket unpack(const unsigned char* data, int len,
                            map<unsigned int, FuABuffer>& fuABuffers);

    // RTP/RTCP 判别：PT 200-204 为 RTCP
    static bool isRtcp(const unsigned char* data, int len) {
        return len >= 2 && (data[1] & 0x7F) >= 200 && (data[1] & 0x7F) <= 204;
    }

    RtpPacketer() = delete;

    static constexpr int RTP_HEADER_SIZE = 12;
};
