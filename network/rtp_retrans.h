#pragma once
#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <map>
#include <QMutex>

// 丢包恢复自闭环模块
// 接收端：检测 seq 间隙 → 小间隙 NACK 重传 / 大间隙直接请求 IDR
// 发送端：环形缓冲保存已发 RTP 包，供对端 NACK 重传查询
class RtpRetrans : public QObject
{
    Q_OBJECT
public:
    static constexpr int MAX_BUFFER_SIZE      = 256;
    static constexpr int SEQ_HALF_RANGE       = 32768;
    static constexpr int SEQ_MODULO           = 65536;
    static constexpr int REORDER_WINDOW       = 16;    // 乱序容忍窗口（包数），窗口内晚到补标记不误报
    static constexpr int MAX_NACK_COUNT       = 30;    // 单次 NACK 最多请求 30 个包
    static constexpr int MAX_IDR_GAP          = 255;   // 超此阈值视为状态异常，直接 IDR
    static constexpr int MIN_NACK_INTERVAL_MS = 200;   // 同一 SSRC 两次 NACK 最小间隔
    static constexpr int MIN_IDR_INTERVAL_MS  = 500;   // 同一 SSRC 两次 IDR 最小间隔

    struct LossRange {
        unsigned short startSeq  = 0;
        unsigned short lossCount = 0;
    };

    explicit RtpRetrans(QObject* parent = nullptr) : QObject(parent) { m_clock.start(); }

    // ---- 发送端 ----
    void savePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    QByteArray getPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端（每收到一个 RTP 包调用一次）----
    void onPacketReceived(unsigned int ssrc, unsigned short seq);

    void cleanSsrc(unsigned int ssrc);

signals:
    void sig_sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count);
    void sig_requestKeyFrame(unsigned int ssrc);

private:
    LossRange checkLoss(unsigned int ssrc, unsigned short seq);

    bool canSendNack(unsigned int ssrc);
    bool canRequestIdr(unsigned int ssrc);

    // ---- 发送端数据结构 ----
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
        unsigned short maxSeq      = 0;   // 窗口内最大序号
        uint16_t      receivedMap  = 0;   // 位图：bit0=maxSeq, bitN=maxSeq-N，窗口内乱序包补标记
        int           validBits    = 0;   // 已观察历史长度，避免把启动前的空位误报为丢包
        bool          isStarted    = false;
    };

    std::map<unsigned int, RingBuf>       m_senders;
    std::map<unsigned int, ReceiverState> m_receivers;
    std::map<unsigned int, qint64>        m_lastNackMs;   // 上次 NACK 时间（elapsed ms）
    std::map<unsigned int, qint64>        m_lastIdrMs;    // 上次 IDR 时间
    QElapsedTimer m_clock;
    mutable QMutex m_mutex;
};
