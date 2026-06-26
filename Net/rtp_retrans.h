#pragma once
#include <QObject>
#include <QByteArray>
#include <map>
#include <QMutex>
// 丢包恢复自闭环模块（对齐 WebRTC NackModule）
// 收包端：检测 seq 间隙 → NACK 重传 → 连续失败升级 IDR
// 发包端：环形缓冲保存已发 RTP 包，供对端 NACK 重传查询
class RtpRetrans : public QObject
{
    Q_OBJECT
public:
    static constexpr int MAX_BUFFER_SIZE  = 256;   // 每个 SSRC 环形缓冲容量
    static constexpr int MAX_NACK_RETRIES = 3;     // NACK 连续失败阈值
    static constexpr int SEQ_HALF_RANGE   = 32768;
    static constexpr int SEQ_MODULO       = 65536;
    static constexpr int RECOVERY_STREAK  = 30;   // consecutive non-gap packets to consider loss recovered

    struct LossRange {
        unsigned short startSeq  = 0;
        unsigned short lossCount = 0;
    };

    explicit RtpRetrans(QObject* parent = nullptr) : QObject(parent) {}

    // ---- 发送端（不变）----
    void savePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    QByteArray getPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端 ----
    // 每收到一个 RTP 包调用一次，内部自闭环处理丢包 → NACK → IDR
    void onPacketReceived(unsigned int ssrc, unsigned short seq);

    void cleanSsrc(unsigned int ssrc);

signals:
    // 向外层请求发送 NACK（Kernel 填 meetingId 后 TCP 发出）
    void sig_sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count);
    // NACK 连续失败 3 次 → 升级请求 IDR（Kernel 查 userId/videoSource 后 TCP 发出）
    void sig_requestKeyFrame(unsigned int ssrc);

private:
    // 检测 seq 间隙（逻辑与旧的 checkLoss 完全一致，仅改为 private）
    LossRange checkLoss(unsigned int ssrc, unsigned short seq);

    // ---- 发送端数据结构（不变）----
    struct StoredPacket {
        unsigned short seq;
        QByteArray     data;
    };
    struct RingBuf {
        StoredPacket packets[MAX_BUFFER_SIZE];
        int          writePos = 0;
        int          count    = 0;
    };

    // ---- 接收端状态 ----
    struct ReceiverState {
        unsigned short lastSeq   = 0;
        bool           isStarted = false;
    };

    // NACK 重试追踪
    struct NackState {
        unsigned short firstLostSeq = 0;
        unsigned short count        = 0;
        int           retries       = 0;
        int           consecutiveOk = 0;
    };

    std::map<unsigned int, RingBuf>       m_senders;
    std::map<unsigned int, ReceiverState> m_receivers;
    std::map<unsigned int, NackState>     m_nackTracker;
    mutable QMutex m_mutex;
};
