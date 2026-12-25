#include "rtp_nack.h"
#include <QtGlobal>
#include <cstdint>

// =========================================================================
// 发送端：按 seq % 256 直接存取已发 RTP 包
// =========================================================================

void RtpNack::savePacket(unsigned int ssrc, unsigned short seq,
                             const QByteArray& rtpPacket)
{
    CachedPacket& slot = m_senders[ssrc][seq % MAX_BUFFER_SIZE];
    slot.seq  = seq;
    slot.data = rtpPacket;
}

QByteArray RtpNack::getPacket(unsigned int ssrc, unsigned short seq)
{
    auto it = m_senders.find(ssrc);
    if (it == m_senders.end()) return {};

    const CachedPacket& slot = it->second[seq % MAX_BUFFER_SIZE];
    if (!slot.data.isEmpty() && slot.seq == seq) return slot.data;
    return {};
}

// =========================================================================
// 接收端：16 位滑动签到表丢包检测
// =========================================================================

RtpNack::LossResult RtpNack::checkLoss(ReceiverState& state, unsigned short seq)
{
    if (!state.isStarted) {
        state.maxSeq      = seq;
        state.receivedMap = 1;
        state.validBits   = 1;
        state.isStarted   = true;
        return {};
    }

    // 16 位有符号差值：自动正确处理 65535 → 0 正向与反向回绕
    const int delta = static_cast<int16_t>(seq - state.maxSeq);

    if (delta == 0) return {}; // 重复包

    // 晚到/乱序包：仍在 16 格窗口内则补签到
    if (delta < 0) {
        const int offset = -delta;
        if (offset < REORDER_WINDOW) {
            state.receivedMap |= static_cast<uint16_t>(1u << offset);
        }
        return {};
    }

    // 突发大丢包：一次跳过超过 16 个包，直接按跳过的间隙决定 NACK 或请求关键帧
    if (delta > REORDER_WINDOW) {
        const unsigned short firstLost = static_cast<unsigned short>(state.maxSeq + 1);
        const int gap = delta - 1;
        state.maxSeq      = seq;
        state.receivedMap = 1;
        state.validBits   = 1;
        if (gap <= MAX_NACK_COUNT) {
            return {firstLost, static_cast<unsigned short>(gap), false};
        }
        return {0, 0, true};
    }

    // 正常推进（1 <= delta <= 16）：扫描被挤出 16 格窗口的老位，0 位即确认丢包
    unsigned short firstLost = 0;
    unsigned short lostCount = 0;
    for (int p = REORDER_WINDOW - 1; p >= REORDER_WINDOW - delta; --p) {
        if (p >= state.validBits) continue;
        if ((state.receivedMap >> p) & 1) {
            if (lostCount > 0) break; // 首个连续丢包段结束
        } else {
            if (lostCount == 0) firstLost = static_cast<unsigned short>(state.maxSeq - p);
            ++lostCount;
        }
    }

    state.receivedMap = (delta == REORDER_WINDOW)
        ? 1
        : static_cast<uint16_t>((state.receivedMap << delta) | 1u);
    state.validBits = qMin(REORDER_WINDOW, state.validBits + delta);
    state.maxSeq = seq;
    return {firstLost, lostCount, false};
}

// =========================================================================
// 接收端：丢包恢复决策
// =========================================================================

void RtpNack::onPacketReceived(unsigned int ssrc, unsigned short seq)
{
    ReceiverState& state = m_receivers[ssrc];
    const LossResult loss = checkLoss(state, seq);
    const qint64 now = m_clock.elapsed();

    if (loss.needKeyFrame) {
        if (now - state.lastKeyFrameMs >= MIN_KEYFRAME_INTERVAL_MS) {
            state.lastKeyFrameMs = now;
            Q_EMIT sig_requestKeyFrame(ssrc);
        }
    } else if (loss.lossCount > 0) {
        if (now - state.lastNackMs >= MIN_NACK_INTERVAL_MS) {
            state.lastNackMs = now;
            Q_EMIT sig_sendNack(ssrc, loss.firstLost, loss.lossCount);
        }
    }
}

void RtpNack::cleanSsrc(unsigned int ssrc)
{
    m_senders.erase(ssrc);
    m_receivers.erase(ssrc);
}
