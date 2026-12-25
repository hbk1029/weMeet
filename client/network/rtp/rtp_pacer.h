#pragma once
#include <QObject>
#include <QQueue>
#include <QTimer>
#include <QElapsedTimer>
#include <functional>

// Bounded video RTP send queue. Audio and RTCP bypass it in RtpSession.
class RtpPacer : public QObject {
public:
    using Sender = std::function<bool(const QByteArray&)>;
    explicit RtpPacer(Sender sender, QObject* parent = nullptr);
    bool enqueue(const QByteArray& packet);
    void clear();
    int pendingPackets() const { return m_queue.size(); }
    static constexpr int MAX_QUEUE_PACKETS = 4096;
private:
    void drain();
    Sender m_sender;
    QTimer m_timer;
    QQueue<QByteArray> m_queue;
    QElapsedTimer m_clock;
    qint64 m_lastNs = 0;
    qint64 m_creditNs = 0;
    static constexpr qint64 PACKET_INTERVAL_NS = 500000;
    static constexpr int MAX_BATCH_PACKETS = 2;
    static constexpr qint64 MAX_CREDIT_NS = PACKET_INTERVAL_NS * 48;
};
