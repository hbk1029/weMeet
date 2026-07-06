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
        state.lastSeq   = seq;
        state.isStarted = true;
        return {0, 0};
    }

    unsigned short prevSeq = state.lastSeq;
    int diff = static_cast<int>(seq) - static_cast<int>(prevSeq);

    // 重复包
    if (diff == 0) return {0, 0};

    // 乱序/晚到/重传（不更新 lastSeq）
    if (diff < 0 && diff >= -SEQ_HALF_RANGE) return {0, 0};

    // 16-bit 序号回绕
    if (diff < -SEQ_HALF_RANGE) {
        int gap = ((SEQ_MODULO - 1) - prevSeq) + seq;
        state.lastSeq = seq;
        // 回绕时 gap 上限：prevSeq~65535 之间的包，最多 SEQ_MODULO 个
        if (gap > 0 && gap <= MAX_NACK_COUNT) {
            return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(gap) };
        }
        // 间隙太大 → 状态异常，直接请求 IDR
        if (gap > MAX_NACK_COUNT && gap <= MAX_IDR_GAP) {
            return {0, gap};
        }
        // 极其巨大的间隙（如 FU-A 导致的误报）→ 重置状态
        state.lastSeq = seq;
        return {0, 0};
    }

    // 正常递增
    state.lastSeq = seq;

    if (diff == 1) return {0, 0};

    // diff > 1：有丢包
    unsigned short gapCount = static_cast<unsigned short>(diff - 1);
    if (gapCount <= MAX_NACK_COUNT) {
        return { static_cast<unsigned short>(prevSeq + 1), gapCount };
    }
    if (gapCount <= MAX_IDR_GAP) {
        return {0, gapCount};
    }
    // 极大间隙 → 状态异常，不报告（可能是编码器重启、SSRC 复用等）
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
