#pragma once
#include <QByteArray>
#include <map>
#include <QMutex>
using namespace std;

class NetMediator;

// NACK 丢包重传：发送端环形缓冲 + 接收端 seq 跳变检测
class RtpRetrans
{
public:
    static constexpr int MAX_BUFFER_SIZE = 256;   // 每个 SSRC 最多缓存 256 个包

    // 丢包区间
    struct LossRange {
        unsigned short startSeq  = 0;   // 第一个丢失的序号
        unsigned short lossCount = 0;   // 丢失数量（0 = 没有丢包）
    };

    RtpRetrans() = default;

    // ---- 发送端 ----
    // 发出 RTP 包后存入环形缓冲，供重传查询
    void savePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    // 按 seq 查找缓冲中的包，找到返回副本，未找到返回空
    QByteArray getPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端 ----
    // 检测序号跳变，返回丢失区间。lossCount==0 表示无丢包
    LossRange checkLoss(unsigned int ssrc, unsigned short seq);

    void cleanSsrc(unsigned int ssrc);
    void setMediator(NetMediator* mediator) { m_pMediator = mediator; }

private:
    struct StoredPacket {
        unsigned short seq;
        QByteArray     data;
    };

    // 环形缓冲：writePos 指向下一次写入位置，count 为有效条目数
    struct RingBuf {
        StoredPacket packets[MAX_BUFFER_SIZE];
        int          writePos = 0;
        int          count    = 0;
    };

    // 接收端状态：每个远端 SSRC 独立追踪
    struct ReceiverState {
        unsigned short lastSeq   = 0;
        bool           isStarted = false;   // 是否已收到第一个包
    };

    map<unsigned int, RingBuf>       m_senders;     // 发送缓冲（SSRC → 环形缓冲）
    map<unsigned int, ReceiverState> m_receivers;   // 接收状态（SSRC → 追踪器）

    NetMediator*   m_pMediator = nullptr;
    mutable QMutex m_mutex;
};
