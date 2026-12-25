#include "rtp_pacer.h"
#include <utility>

RtpPacer::RtpPacer(Sender sender, QObject* parent)
    : QObject(parent), m_sender(std::move(sender))
{
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &RtpPacer::drain);
}

bool RtpPacer::enqueue(const QByteArray& packet)
{
    if (packet.isEmpty() || m_queue.size() >= MAX_QUEUE_PACKETS) return false;
    m_queue.enqueue(packet);
    if (!m_timer.isActive()) {
        m_clock.restart();
        m_lastNs = m_creditNs = 0;
        m_timer.start(1);
    }
    return true; // Queued, not yet written to the socket.
}

void RtpPacer::clear()
{
    m_timer.stop();
    m_queue.clear();
    m_clock.invalidate();
    m_lastNs = m_creditNs = 0;
}

void RtpPacer::drain()
{
    const qint64 now = m_clock.nsecsElapsed();
    m_creditNs = qMin(MAX_CREDIT_NS, m_creditNs + qMax<qint64>(0, now - m_lastNs));
    m_lastNs = now;
    const int allowance = qMin(MAX_BATCH_PACKETS, int(m_creditNs / PACKET_INTERVAL_NS));
    int sent = 0;
    bool blocked = false;
    while (!m_queue.isEmpty() && sent < allowance) {
        if (!m_sender(m_queue.head())) { blocked = true; break; }
        m_queue.dequeue();
        ++sent;
    }
    m_creditNs -= sent * PACKET_INTERVAL_NS;
    if (m_queue.isEmpty()) clear();
    else m_timer.setInterval(!blocked && m_creditNs >= PACKET_INTERVAL_NS ? 0 : 1);
}
