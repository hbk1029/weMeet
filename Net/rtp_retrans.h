#pragma once
#include <QByteArray>
#include <map>
using namespace std;

class NetMediator;

// NACK 丢包重传：发送端 Ring Buffer + 接收端 seq 跳变检测
class RtpRetrans
{
public:
    RtpRetrans() = default;

    // ---- 发送端 ----
    // 发出 RTP 包后存入环形缓冲（每个 SSRC 独立缓冲，最多 256 个包）
    void storePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    // NACK 到达时查找缓冲中的包，找到返回副本，未找到返回空 QByteArray
    QByteArray findPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端 ----
    // 检测序列号跳变：返回 true 表示有丢包，firstLost/count 为丢失范围
    bool checkLoss(unsigned int ssrc, unsigned short seq,
                   unsigned short& firstLost, unsigned short& count);

    void cleanSsrc(unsigned int ssrc);  // 清理发送缓冲和接收端 lastSeq
    void setMediator(NetMediator* mediator) { m_pMediator = mediator; }

private:
    static constexpr int RING_SIZE = 256;

    struct StoredPacket {
        unsigned short seq;
        QByteArray data;
    };

    struct SendBuf {
        StoredPacket packets[256];
        int writePos = 0;  // 下次写入位置
        int count = 0;     // 当前有效条目数（< RING_SIZE 时递增）
    };

    map<unsigned int, SendBuf> m_sendBufs;       // 发送端：每个 SSRC 的环形缓冲
    map<unsigned int, unsigned short> m_lastSeqs; // 接收端：每个 SSRC 上次收到的 seq
    NetMediator* m_pMediator = nullptr;               // 用于重传时的 UDP 发送
};
