#ifndef RTP_PACKETER_H
#define RTP_PACKETER_H

#include <cstdint>
#include <QByteArray>
#include <QList>
#include <map>

// Payload Type 定义
enum RtpPT : uint8_t {
    PT_OPUS   = 96,
    PT_H264   = 97,
    PT_SCREEN = 98
};

// 一个 RTP 包（解包后返回）
struct RtpPacket {
    uint32_t ssrc;
    uint8_t  pt;
    uint16_t seq;
    uint32_t timestamp;
    bool     marker;
    QByteArray payload;
};

// RTP 封包/解包 + FU-A 分片/重组
class RtpPacketer
{
public:
    // 封包：输入编码payload，输出1个或多个RTP包（H.264 > MTU时FU-A分片）
    static QList<QByteArray> pack(
        const uint8_t* payload, int payloadLen,
        uint32_t ssrc, uint8_t pt,
        uint16_t& seq, uint32_t timestamp,
        uint16_t mtu = 1400);

    // 解包：输入原始UDP数据，输出完整帧（FU-A收齐后返回）
    RtpPacket unpack(const uint8_t* data, int len);

    // 清理指定SSRC的分片缓冲（远端退出时调用）
    void cleanSsrc(uint32_t ssrc);

private:
    struct FuABuffer {
        QList<QByteArray> fragments;
        uint16_t startSeq = 0;
    };
    std::map<uint32_t, FuABuffer> m_fuABuffers;

    static void writeRtpHeader(uint8_t* buf, uint8_t pt, bool marker,
                               uint16_t seq, uint32_t timestamp, uint32_t ssrc);
    static void readRtpHeader(const uint8_t* buf, uint8_t& pt, bool& marker,
                              uint16_t& seq, uint32_t& timestamp, uint32_t& ssrc);

    static constexpr int RTP_HEADER_SIZE = 12;
};

#endif // RTP_PACKETER_H
