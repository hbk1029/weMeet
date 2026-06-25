#include "rtp_retrans.h"
#include "../Mediator/net_mediator.h"
#include <QMutexLocker>

// =========================================================================
// 发送端：缓存已发出的 RTP 包
// =========================================================================

void RtpRetrans::savePacket(unsigned int ssrc, unsigned short seq,
                             const QByteArray& rtpPacket)
{
    QMutexLocker lock(&m_mutex);
    RingBuf& buf = m_senders[ssrc];

    // writePos 永远在 [0, MAX_BUFFER_SIZE) 之内（取模保证）
    buf.packets[buf.writePos].seq  = seq;
    buf.packets[buf.writePos].data = rtpPacket;
    buf.writePos = (buf.writePos + 1) % MAX_BUFFER_SIZE;
    if (buf.count < MAX_BUFFER_SIZE)
        buf.count++;
}

// =========================================================================
// 发送端：按 seq 查找缓冲中的包（NACK 重传时调用）
// =========================================================================

QByteArray RtpRetrans::getPacket(unsigned int ssrc, unsigned short seq)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_senders.find(ssrc);
    if (it == m_senders.end()) return {};

    RingBuf& buf = it->second;
    if (buf.count <= 0) return {};

    // 最旧条目 = 满时 writePos 即最旧（下一个要覆写的），未满时从 0 开始
    int oldest = (buf.count >= MAX_BUFFER_SIZE) ? buf.writePos : 0;

    for (int i = 0; i < buf.count; i++) {
        int idx = (oldest + i) % MAX_BUFFER_SIZE;   // 取模保证 idx 合法
        if (buf.packets[idx].seq == seq)
            return buf.packets[idx].data;
    }
    return {};
}

// =========================================================================
// 接收端：检测序列号跳变（每次收到 RTP 包时调用）
// =========================================================================

RtpRetrans::LossRange RtpRetrans::checkLoss(unsigned int ssrc, unsigned short seq)
{
    QMutexLocker lock(&m_mutex);
    auto& state = m_receivers[ssrc];   // 首次访问自动创建，isStarted=false

    // ---- 第一个包 → 只记基准，无丢包 ----
    if (!state.isStarted) {
        state.lastSeq   = seq;
        state.isStarted = true;
        return {0, 0};
    }

    unsigned short prevSeq = state.lastSeq;
    int diff = static_cast<int>(seq) - static_cast<int>(prevSeq);

    // ---- 重复包 → 忽略 ----
    if (diff == 0) return {0, 0};

    // ---- 序号往回跳，但没超过半个序号空间（32768）→ 乱序/晚到/重传 ----
    // 不动 lastSeq，避免正常的乱序到达被误判为丢包
    if (diff < 0 && diff > -32768) return {0, 0};

    // ---- 16-bit 序号回绕：lastSeq 接近 65535，seq 已绕回 0 附近 ----
    // diff 会非常负（< -32768），此时逐个计算跨越 65535→0 边界的丢包
    if (diff < -32768) {
        // gap = 从 lastSeq+1 到 65535 的个数 + 从 0 到 seq-1 的个数
        //    = (65535 - lastSeq) + seq
        int gap = (65535 - prevSeq) + seq;
        state.lastSeq = seq;
        if (gap > 0)
            return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(gap) };
        return {0, 0};   // 刚好接上，无丢包
    }

    // ---- 以下 diff > 0：正常递增 ----
    state.lastSeq = seq;

    // diff == 1 → 紧挨着上一个包，无丢包
    if (diff == 1) return {0, 0};

    // diff > 1 → 中间漏了 (diff-1) 个包
    return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(diff - 1) };
}

// =========================================================================
// 清理（对端退出会议时调用）
// =========================================================================

void RtpRetrans::cleanSsrc(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_senders.erase(ssrc);
    m_receivers.erase(ssrc);
}
