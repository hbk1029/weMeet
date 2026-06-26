#include "rtp_retrans.h"
#include <QMutexLocker>

// =========================================================================
// 发送端：缓存已发出的 RTP 包（不变）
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
// 接收端：丢包检测（private，逻辑与旧版完全一致）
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
        if (gap > 0)
            return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(gap) };
        return {0, 0};
    }

    // 正常递增
    state.lastSeq = seq;

    if (diff == 1) return {0, 0};

    return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(diff - 1) };
}

// =========================================================================
// 接收端：丢包恢复状态机（核心新增逻辑）
// =========================================================================

void RtpRetrans::onPacketReceived(unsigned int ssrc, unsigned short seq)
{
    bool shouldNack = false;
    unsigned short nackStart = 0, nackCount = 0;
    bool shouldIdr = false;
    unsigned int idrSsrc = ssrc;

    {
        QMutexLocker lock(&m_mutex);

        LossRange loss = checkLoss(ssrc, seq);

        if (loss.lossCount > 0) {
            shouldNack  = true;
            nackStart   = loss.startSeq;
            nackCount   = loss.lossCount;

            NackState& ns = m_nackTracker[ssrc];
            ns.firstLostSeq  = loss.startSeq;
            ns.count         = loss.lossCount;
            ns.retries++;
            ns.consecutiveOk = 0;

            if (ns.retries >= MAX_NACK_RETRIES) {
                shouldIdr    = true;
                ns.retries       = 0;
                ns.consecutiveOk = 0;
            }
        } else {
            // No gap — count toward recovery streak
            auto it = m_nackTracker.find(ssrc);
            if (it != m_nackTracker.end() && it->second.retries > 0) {
                it->second.consecutiveOk++;
                if (it->second.consecutiveOk >= RECOVERY_STREAK) {
                    it->second.retries       = 0;
                    it->second.consecutiveOk = 0;
                }
            }
        }
    } // unlock before emit

    if (shouldNack)
        Q_EMIT sig_sendNack(ssrc, nackStart, nackCount);
    if (shouldIdr)
        Q_EMIT sig_requestKeyFrame(idrSsrc);
}

// =========================================================================
// 清理
// =========================================================================

void RtpRetrans::cleanSsrc(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_senders.erase(ssrc);
    m_receivers.erase(ssrc);
    m_nackTracker.erase(ssrc);
}
