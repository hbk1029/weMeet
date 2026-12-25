#pragma once
#include <QObject>
#include <QByteArray>
#include <QElapsedTimer>
#include <array>
#include <map>

// 丢包恢复模块（运行于主线程）
// 发送端：256 格循环缓冲保存已发 RTP 包，供对端 NACK 查询重传
// 接收端：16 包乱序窗口检测丢包 → 小丢包发 NACK / 大丢包请求关键帧
class RtpNack : public QObject
{
    Q_OBJECT
public:
    static constexpr int MAX_BUFFER_SIZE          = 256; // 2 的幂且整除 65536，可直接 seq % 256 定位
    static constexpr int REORDER_WINDOW           = 16;  // 乱序容忍窗口（包数），窗口内晚到补签到不误报
    static constexpr int MAX_NACK_COUNT           = 30;  // 单次 NACK 上限，超出直接请求关键帧
    static constexpr int MIN_NACK_INTERVAL_MS     = 200; // 同一 SSRC 两次 NACK 最小间隔
    static constexpr int MIN_KEYFRAME_INTERVAL_MS = 500; // 同一 SSRC 两次关键帧请求最小间隔

    explicit RtpNack(QObject* parent = nullptr) : QObject(parent) { m_clock.start(); }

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
    struct LossResult {
        unsigned short firstLost    = 0;
        unsigned short lossCount    = 0;
        bool           needKeyFrame = false;
    };

    // 发送端：按 seq % MAX_BUFFER_SIZE 直接索引的 O(1) 缓存
    struct CachedPacket {
        unsigned short seq = 0;
        QByteArray     data;
    };
    using SendCache = std::array<CachedPacket, MAX_BUFFER_SIZE>;

    // 接收端：16 位滑动签到表 + 限速时间戳
    struct ReceiverState {
        unsigned short maxSeq         = 0;
        uint16_t       receivedMap    = 0; // bit0=maxSeq, bitN=maxSeq-N
        int            validBits      = 0; // 已观察包数，避免把启动前空位误报为丢包
        bool           isStarted      = false;
        qint64         lastNackMs     = -MIN_NACK_INTERVAL_MS;
        qint64         lastKeyFrameMs = -MIN_KEYFRAME_INTERVAL_MS;
    };

    LossResult checkLoss(ReceiverState& state, unsigned short seq);

    std::map<unsigned int, SendCache>     m_senders;
    std::map<unsigned int, ReceiverState> m_receivers;
    QElapsedTimer m_clock;
};
