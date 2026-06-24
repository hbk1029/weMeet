#include "rtp_retrans.h"
#include "../Mediator/inet_mediator.h"
#include <cstring>

// ---- 发送端：存储已发出的 RTP 包 ----
void RtpRetrans::storePacket(unsigned int ssrc, unsigned short seq,
                              const QByteArray& rtpPacket)
{
    SendBuf& buf = m_sendBufs[ssrc];
    StoredPacket& slot = buf.packets[buf.writePos];
    slot.seq = seq;
    slot.data = rtpPacket;
    buf.writePos = (buf.writePos + 1) % RING_SIZE;
    if (buf.count < RING_SIZE) buf.count++;
}

// ---- 发送端：按 seq 查找缓冲中的包 ----
QByteArray RtpRetrans::findPacket(unsigned int ssrc, unsigned short seq)
{
    auto it = m_sendBufs.find(ssrc);
    if (it == m_sendBufs.end()) return {};

    SendBuf& buf = it->second;
    // 从最旧条目开始线性搜索
    int oldestIdx = (buf.count < RING_SIZE)
        ? 0
        : buf.writePos;  // 环形满时 writePos 指向最旧条目
    for (int i = 0; i < buf.count; i++) {
        int idx = (oldestIdx + i) % RING_SIZE;
        if (buf.packets[idx].seq == seq)
            return buf.packets[idx].data;
    }
    return {};
}

// ---- 接收端：检测序列号跳变 ----
// 处理四种情况：(1)正常递增 (2)突发大量丢包 (3)晚到/乱序/重传包 (4)16位回绕
// 声明为可重置计数器（避免 static 状态残留）
bool RtpRetrans::checkLoss(unsigned int ssrc, unsigned short seq,
                            unsigned short& firstLost, unsigned short& count)
{
    auto it = m_lastSeqs.find(ssrc);
    if (it == m_lastSeqs.end()) {
        m_lastSeqs[ssrc] = seq;
        return false;
    }

    unsigned short lastSeq = it->second;
    int diff = static_cast<int>(seq) - static_cast<int>(lastSeq);

    if (diff == 0) return false;  // 重复包

    if (diff > 0) {
        // seq > lastSeq：正常递增或有丢包
        it->second = seq;  // 总是更新，避免反复报告同一个大 gap
        if (diff > 1) {
            count = static_cast<unsigned short>(diff - 1);
            firstLost = lastSeq + 1;
            return true;  // 任何 gap（包括大 gap）都触发 IDR 请求
        }
        return false;
    } else {
        // seq < lastSeq：晚到/乱序/重传包，或 16 位回绕
        if (diff < -32768) {
            // 16 位回绕：lastSeq 在 65535 附近，seq 已回到 0
            int gap = (65535 - lastSeq) + seq;
            if (gap > 0) {
                count = static_cast<unsigned short>(gap);
                firstLost = lastSeq + 1;
                it->second = seq;
                return true;
            }
            it->second = seq;
            return false;
        }
        // 晚到/重传包：不更新 lastSeq
        return false;
    }
}

// ---- 清理 ----
void RtpRetrans::cleanSsrc(unsigned int ssrc)
{
    m_sendBufs.erase(ssrc);
    m_lastSeqs.erase(ssrc);
}
