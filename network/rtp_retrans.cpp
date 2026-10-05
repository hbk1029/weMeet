#include "rtp_retrans.h"
#include <QMutexLocker>

// =========================================================================
// 发送端：缓存已发出的 RTP 包
// =========================================================================

void RtpRetrans::savePacket(unsigned int ssrc, unsigned short seq,
                             const QByteArray& rtpPacket)
{
    QMutexLocker lock(&m_mutex);
    RingBuf& buf = m_senders[ssrc];

    buf.packets[buf.writePos].seq  = seq;
    buf.packets[buf.writePos].data = rtpPacket;
    buf.writePos = (buf.writePos + 1) % MAX_BUFFER_SIZE;
    if (buf.count < MAX_BUFFER_SIZE)
        buf.count++;
}

QByteArray RtpRetrans::getPacket(unsigned int ssrc, unsigned short seq)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_senders.find(ssrc);
    if (it == m_senders.end()) return {};

    RingBuf& buf = it->second;
    if (buf.count <= 0) return {};

    int oldest = (buf.count >= MAX_BUFFER_SIZE) ? buf.writePos : 0;

    for (int i = 0; i < buf.count; i++) {
        int idx = (oldest + i) % MAX_BUFFER_SIZE;
        if (buf.packets[idx].seq == seq)
            return buf.packets[idx].data;
    }
    return {};
}

// =========================================================================
// 接收端：丢包检测
// =========================================================================

RtpRetrans::LossRange RtpRetrans::checkLoss(unsigned int ssrc, unsigned short seq)
{
    // 调用方负责持有 m_mutex
    auto& state = m_receivers[ssrc];

    if (!state.isStarted) {
        state.maxSeq      = seq;
        state.receivedMap = 1;           // bit 0 = 当前包
        state.validBits   = 1;
        state.isStarted   = true;
        return {0, 0};
    }

    int diff = static_cast<int>(seq) - static_cast<int>(state.maxSeq);

    // ---- 重复包 ----
    if (diff == 0) return {0, 0};

    // ---- 乱序/晚到：在窗口内则补标记，阻止后续误报 ----
    if (diff < 0 && diff >= -SEQ_HALF_RANGE) {
        int offset = state.maxSeq - seq;
        if (offset < REORDER_WINDOW)
            state.receivedMap |= (1u << offset);
        return {0, 0};
    }

    // ---- 16-bit 序号回绕 ----
    if (diff < -SEQ_HALF_RANGE) {
        unsigned short firstLost = 0, lostCount = 0;
        for (int p = REORDER_WINDOW - 1; p >= 0; p--) {
            if (p >= state.validBits) continue;
            if ((state.receivedMap >> p) & 1) {
                if (firstLost != 0) break;
            } else {
                if (firstLost == 0) firstLost = state.maxSeq - p;
                lostCount++;
            }
        }
        state.maxSeq      = seq;
        state.receivedMap = 1;
        state.validBits   = 1;
        if (lostCount > 0 && lostCount <= MAX_NACK_COUNT)
            return {firstLost, lostCount};
        if (lostCount > MAX_NACK_COUNT && lostCount <= MAX_IDR_GAP)
            return {0, lostCount};
        return {0, 0};
    }

    // ---- 新包（seq > maxSeq）：推进位图窗口 ----
    int shift = diff;
    unsigned short firstLost = 0, lostCount = 0;

    // 扫描被挤出窗口的位（高位→低位 = 最老→最新），0 位 = 确认丢包
    int scanEnd = (shift >= REORDER_WINDOW) ? 0 : REORDER_WINDOW - shift;

    for (int p = REORDER_WINDOW - 1; p >= scanEnd; p--) {
        if (p >= state.validBits) continue;
        if ((state.receivedMap >> p) & 1) {
            if (firstLost != 0) break;         // 连续丢包段结束
        } else {
            if (firstLost == 0) firstLost = state.maxSeq - p;
            lostCount++;
        }
    }

    // 推进位图：左移 shift 位，bit 0 置 1
    state.receivedMap = ((state.receivedMap << shift) | 1) & 0xFFFF;
    state.validBits = qMin(REORDER_WINDOW, state.validBits + shift);
    state.maxSeq = seq;

    if (lostCount > 0 && lostCount <= MAX_NACK_COUNT)
        return {firstLost, lostCount};
    if (lostCount > MAX_NACK_COUNT && lostCount <= MAX_IDR_GAP)
        return {0, lostCount};
    return {0, 0};
}

// =========================================================================
// 接收端：丢包恢复决策
// =========================================================================

void RtpRetrans::onPacketReceived(unsigned int ssrc, unsigned short seq)
{
    LossRange loss;
    {
        QMutexLocker lock(&m_mutex);

        // 时钟已在构造函数中启动
        loss = checkLoss(ssrc, seq);
    }

    if (loss.lossCount == 0) return;

    if (loss.lossCount <= MAX_NACK_COUNT && loss.startSeq > 0) {
        // 小间隙：NACK 请求重传（需限速）
        if (canSendNack(ssrc)) {
            QMutexLocker lock(&m_mutex);
            m_lastNackMs[ssrc] = m_clock.elapsed();
            lock.unlock();
            Q_EMIT sig_sendNack(ssrc, loss.startSeq, loss.lossCount);
        }
    } else {
        // 大间隙或纯计数：直接请求 IDR（需限速）
        if (canRequestIdr(ssrc)) {
            QMutexLocker lock(&m_mutex);
            m_lastIdrMs[ssrc] = m_clock.elapsed();
            lock.unlock();
            Q_EMIT sig_requestKeyFrame(ssrc);
        }
    }
}

bool RtpRetrans::canSendNack(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_lastNackMs.find(ssrc);
    if (it == m_lastNackMs.end()) return true;
    return (m_clock.elapsed() - it->second) >= MIN_NACK_INTERVAL_MS;
}

bool RtpRetrans::canRequestIdr(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_lastIdrMs.find(ssrc);
    if (it == m_lastIdrMs.end()) return true;
    return (m_clock.elapsed() - it->second) >= MIN_IDR_INTERVAL_MS;
}

// =========================================================================
// 清理
// =========================================================================

void RtpRetrans::cleanSsrc(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_senders.erase(ssrc);
    m_receivers.erase(ssrc);
    m_lastNackMs.erase(ssrc);
    m_lastIdrMs.erase(ssrc);
}
