#include "rtcp_manager.h"
#include "../rtp/rtp_packeter.h"
#include "common/trace_log.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>

namespace {

// RTCP RR 协议常量（RFC 3550）
constexpr uint8_t  RTCP_VERSION   = 2;
constexpr uint8_t  RTCP_RR        = 201;    // 接收报告类型号
constexpr int      HEADER_SIZE    = 8;      // 公共头字节数
constexpr int      RR_BLOCK_SIZE  = 24;     // 单个报告块字节数
constexpr int      RR_SIZE        = HEADER_SIZE + RR_BLOCK_SIZE;
constexpr uint32_t AUDIO_CLOCK    = 48000;  // 音频 RTP 时钟频率（Hz）
constexpr uint32_t VIDEO_CLOCK    = 90000;  // 视频 RTP 时钟频率（Hz）
constexpr uint32_t VIDEO_PAUSE_MS = 1000;   // 视频断流超 1 秒重置接收基准（防切层误报丢包）

// AIMD 码率自适应参数（降得快、升得慢）
constexpr int   MIN_BITRATE = 100000;  // 最低码率 100 kbps
constexpr int   CAMERA_STEP = 100000;  // 摄像头每次升 100 kbps
constexpr int   SCREEN_STEP = 150000;  // 屏幕每次升 150 kbps
constexpr float HIGH_LOSS   = 0.05f;   // 丢包 > 5% 立刻降码率
constexpr float LOW_LOSS    = 0.02f;   // 丢包 < 2% 累计升码率
constexpr float DROP_RATIO  = 0.80f;   // 降码率倍率（×0.8）
constexpr int   RISE_COUNT  = 3;       // 连续 3 次低丢包才升码率

} // namespace

// =========================================================================
// 1. 会话配置与收包入口
// =========================================================================

void RtcpManager::addLocalStream(uint32_t ssrc, StreamType streamType, int maxBitrate)
{
    if (ssrc == 0 || streamType == STREAM_AUDIO || maxBitrate <= 0) return;
    LocalStream& s = m_localStreams[ssrc];
    s = LocalStream{};
    s.type       = streamType;
    s.bitrate    = maxBitrate;
    s.maxBitrate = maxBitrate;
}

void RtcpManager::removeRemoteStream(uint32_t ssrc)
{
    m_remoteStreams.erase(ssrc);
}

void RtcpManager::onRtpReceived(uint32_t ssrc, uint16_t seq, uint32_t rtpTimestamp,
                                uint32_t recvMs, uint8_t pt)
{
    if (ssrc == 0) return;
    RemoteStream& s = m_remoteStreams[ssrc];

    // 视频/屏幕流断流超过 1 秒后恢复（如 SFU 切档），重置基准避免把跳过的序号当成丢包
    if (pt != PT_AUDIO && s.packetCount > 0
        && static_cast<uint32_t>(recvMs - s.recvMs) >= VIDEO_PAUSE_MS) {
        s = RemoteStream{};
    }

    if (s.packetCount == 0) {
        s.packetCount  = 1;
        s.baseSeq      = seq;
        s.maxSeq       = seq;
        s.rtpTimestamp = rtpTimestamp;
        s.recvMs       = recvMs;
        return;
    }

    ++s.packetCount;

    // 16-bit 有符号差值：正确处理 65535→0 回绕，且迟到乱序旧包不会倒退 maxSeq
    const int16_t seqDelta = static_cast<int16_t>(seq - s.maxSeq);
    if (seqDelta > 0) {
        if (seq < s.maxSeq) ++s.seqCycles;
        s.maxSeq = seq;
    }

    // RFC 3550 §6.4.1 到达间抖动：J += (|D| - J) / 16，D = 到达间隔 - 发送间隔（RTP 时钟单位）
    const uint32_t clockRate = (pt == PT_AUDIO) ? AUDIO_CLOCK : VIDEO_CLOCK;
    const int64_t arrivalDiffTs =
        static_cast<int64_t>(static_cast<uint32_t>(recvMs - s.recvMs))
        * static_cast<int64_t>(clockRate) / 1000;
    const int64_t rtpDiffTs   = static_cast<int32_t>(rtpTimestamp - s.rtpTimestamp);
    const double  transitDiff = std::abs(static_cast<double>(arrivalDiffTs - rtpDiffTs));
    s.jitter += (transitDiff - s.jitter) / 16.0;

    s.rtpTimestamp = rtpTimestamp;
    s.recvMs       = recvMs;
}

// 消费收到的 RR：解析对端汇报的我方丢包率，供下次 adjustBitrates() 使用
void RtcpManager::onRtcpReceived(const unsigned char* data, int len)
{
    if (!data || len < HEADER_SIZE) return;
    if ((data[0] >> 6) != RTCP_VERSION || data[1] != RTCP_RR) return;

    const int reportCount = data[0] & 0x1F;
    for (int i = 0; i < reportCount; ++i) {
        const unsigned char* block = data + HEADER_SIZE + i * RR_BLOCK_SIZE;
        if (block + RR_BLOCK_SIZE > data + len) break;

        auto it = m_localStreams.find(qFromBigEndian<quint32>(block));
        if (it == m_localStreams.end()) continue;

        // 同一周期内若收到多人的 RR，取最差丢包率避免好网络接收端掩盖拥塞
        const float loss = static_cast<float>(block[4]) / 256.0f;
        it->second.lossRate = std::max(it->second.lossRate, loss);
    }
}

// =========================================================================
// 2. 生产 RR
// =========================================================================

void RtcpManager::sendReceiverReports()
{
    if (m_reporterSsrc == 0) return;

    for (auto& kv : m_remoteStreams) {
        RemoteStream& s = kv.second;
        if (s.packetCount == s.reportedPackets) continue;  // 本周期无新收包则跳过，防假 0% 丢包

        const QByteArray pkt = buildReceiverReport(kv.first, s);
        const uint32_t extMaxSeq = (s.seqCycles << 16) | s.maxSeq;
        s.reportedExpected = extMaxSeq - s.baseSeq + 1;
        s.reportedPackets  = s.packetCount;
        Q_EMIT sig_sendPacket(pkt);
    }
}

QByteArray RtcpManager::buildReceiverReport(uint32_t ssrc, const RemoteStream& s) const
{
    // 零初始化：累计丢包(13..15) 与未使用的 LSR/DLSR(24..31) 按 RFC 3550 保持为 0
    QByteArray pkt(RR_SIZE, '\0');
    auto* buf = reinterpret_cast<unsigned char*>(pkt.data());

    // 计算本周期（自上次发 RR 以来）增量丢包率，编码为 0~255（对应 0%~100%）
    const uint32_t extMaxSeq     = (s.seqCycles << 16) | s.maxSeq;
    const uint32_t expected      = extMaxSeq - s.baseSeq + 1;
    const uint32_t expectedDelta = expected > s.reportedExpected ? (expected - s.reportedExpected) : 0;
    const uint32_t receivedDelta = s.packetCount - s.reportedPackets;
    uint8_t lossByte = 0;
    if (expectedDelta > receivedDelta) {
        const uint64_t scaled = (static_cast<uint64_t>(expectedDelta - receivedDelta) * 256ULL) / expectedDelta;
        lossByte = static_cast<uint8_t>(std::min<uint64_t>(scaled, 255ULL));
    }

    // 公共头（8B）：V=2 P=0 RC=1，PT=201，length=32位字数-1，汇报方 SSRC
    buf[0] = static_cast<unsigned char>((RTCP_VERSION << 6) | 1);
    buf[1] = RTCP_RR;
    qToBigEndian<quint16>(static_cast<quint16>((RR_SIZE / 4) - 1), buf + 2);
    qToBigEndian<quint32>(m_reporterSsrc, buf + 4);

    // Report Block（24B）：被汇报 SSRC、丢包率、累计丢包(0)、扩展最大序号、抖动、LSR(0)、DLSR(0)
    qToBigEndian<quint32>(ssrc, buf + 8);
    buf[12] = lossByte;
    qToBigEndian<quint32>(extMaxSeq, buf + 16);
    qToBigEndian<quint32>(static_cast<uint32_t>(s.jitter), buf + 20);
    return pkt;
}

// =========================================================================
// 3. AIMD 码率自适应
// =========================================================================

void RtcpManager::adjustBitrates()
{
    for (auto& kv : m_localStreams) {
        const uint32_t ssrc = kv.first;
        LocalStream& s = kv.second;
        if (s.lossRate < 0.0f) continue;

        // 消费本周期丢包反馈，避免无新 RR 时在后续周期重复计次
        const float loss = s.lossRate;
        s.lossRate = -1.0f;

        // 中间稳定区 [2%, 5%]：重置低丢包计数，保持当前码率
        if (loss >= LOW_LOSS && loss <= HIGH_LOSS) {
            s.lowLossCount = 0;
            continue;
        }

        int newBitrate = s.bitrate;
        if (loss > HIGH_LOSS) {
            // 高丢包：乘性降码率（×0.8），不低于下限
            s.lowLossCount = 0;
            newBitrate = std::max(MIN_BITRATE,
                                  static_cast<int>(s.bitrate * DROP_RATIO));
        } else {
            // 低丢包：连续 3 周期才加性升码率，不超过本流自身上限
            if (++s.lowLossCount < RISE_COUNT) continue;
            s.lowLossCount = 0;
            const int step = (s.type == STREAM_SCREEN) ? SCREEN_STEP : CAMERA_STEP;
            newBitrate = std::min(s.maxBitrate, s.bitrate + step);
        }

        if (newBitrate == s.bitrate) continue;

        TRACE("RTCP_AIMD ssrc=%u loss=%.1f%% bitrate=%d->%d",
              ssrc, loss * 100.0f, s.bitrate, newBitrate);
        s.bitrate = newBitrate;
        Q_EMIT sig_bitrateChanged(ssrc, newBitrate);
    }
}
