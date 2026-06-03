#ifndef RTP_PACKETER_H
#define RTP_PACKETER_H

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

// 一个 RTP 包（解包后返回）
struct RtpPacket {
    unsigned int ssrc;
    unsigned char  pt;
    unsigned short seq;
    unsigned int timestamp;
    bool     marker;
    QByteArray payload;
};

// RTP 封包/解包 + FU-A 分片/重组
class RtpPacketer
{
public:
    // 封包：输入编码payload，输出1个或多个RTP包（H.264 > MTU时FU-A分片）
    static QList<QByteArray> pack(
        const unsigned char* payload, int payloadLen,
        unsigned int ssrc, unsigned char pt,
        unsigned short& seq, unsigned int timestamp,
        unsigned short mtu = 1400);

    // 解包：输入原始UDP数据，输出完整帧（FU-A收齐后返回）
    RtpPacket unpack(const unsigned char* data, int len);

    // 清理指定SSRC的分片缓冲（远端退出时调用）
    void cleanSsrc(unsigned int ssrc);

private:
    struct FuABuffer {
        QList<QByteArray> fragments;
        unsigned short startSeq = 0;
    };
    map<unsigned int, FuABuffer> m_fuABuffers;

    static void writeRtpHeader(unsigned char* buf, unsigned char pt, bool marker,
                               unsigned short seq, unsigned int timestamp, unsigned int ssrc);
    static void readRtpHeader(const unsigned char* buf, unsigned char& pt, bool& marker,
                              unsigned short& seq, unsigned int& timestamp, unsigned int& ssrc);

    static constexpr int RTP_HEADER_SIZE = 12;
};

#endif // RTP_PACKETER_H
