#include "rtcp_manager.h"
#include "../rtp/rtp_packeter.h"
#include <QDebug>
#include <QMutexLocker>
#include <vector>
#include <QElapsedTimer>
#include <QtEndian>
#include <chrono>

// =========================================================================
// 内部时间工具
// =========================================================================

// NTP 时间戳：高 32 位 = 1900 年起的秒数，低 32 位 = 秒的小数 / 2^32
// 例如 1.5 秒 = high=1, low=0x80000000
RtcpManager::NtpTime RtcpManager::getCurrentNtp()
{
    using namespace std::chrono;
    auto us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    unsigned long long totalUs = static_cast<unsigned long long>(us);

    // Unix 微秒 → NTP 秒 = Unix秒 + NTP_DELTA_SEC
    unsigned long long ntpSec  = totalUs / 1000000ULL + NTP_DELTA_SEC;
    // 余数微秒 → 32-bit 小数：usec × 2^32 / 10^6
    unsigned long long ntpFrac = ((totalUs % 1000000ULL) << 32) / 1000000ULL;

    return { static_cast<unsigned int>(ntpSec), static_cast<unsigned int>(ntpFrac) };
}

// 单调毫秒时钟（QElapsedTimer），仅用于计算本地时间差
unsigned int RtcpManager::steadyNowMs()
{
    static QElapsedTimer t;
    if (!t.isValid()) t.start();
    return static_cast<unsigned int>(t.elapsed());
}

// =========================================================================
// RTCP 包构建（纯函数，不访问成员变量）
// =========================================================================

QByteArray RtcpManager::buildSenderReport(unsigned int ssrc, unsigned int packetCount,
                                           unsigned int byteCount, unsigned int rtpTimestamp)
{
    QByteArray pkt(SR_BYTES, Qt::Uninitialized);
    unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());

    // 公共头：V=2 P=0 RC=0
    buf[0] = VERSION << 6;
    buf[1] = PT_SR;
    qToBigEndian((SR_BYTES / 4) - 1, buf + 2);    // length = 32-bit word 数 - 1
    qToBigEndian(ssrc, buf + 4);

    // 发送者信息（offset 8-27）
    NtpTime ntp = getCurrentNtp();
    qToBigEndian( ntp.high, buf + 8);
    qToBigEndian(ntp.low, buf + 12);
    qToBigEndian(rtpTimestamp, buf + 16);
    qToBigEndian(packetCount, buf + 20);
    qToBigEndian(byteCount, buf + 24);

    return pkt;
}

QByteArray RtcpManager::buildReceiverReport(unsigned int reporterSsrc, unsigned int reporteeSsrc,
                                             unsigned char fracLost, unsigned int extMaxSeq,
                                             unsigned int jitter, unsigned int lsr, unsigned int dlsr)
{
    QByteArray pkt(RR_BYTES, Qt::Uninitialized);
    unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());

    // 公共头：V=2 P=0 RC=1（1 个 report block）
    buf[0] = (VERSION << 6) | 1;
    buf[1] = PT_RR;
    qToBigEndian((RR_BYTES / 4) - 1, buf + 2);
    qToBigEndian(reporterSsrc, buf + 4);

    // Report block（offset 8-31）
    qToBigEndian( reporteeSsrc, buf + 8);
    buf[12] = fracLost;
    buf[13] = buf[14] = buf[15] = 0;             // cumulative lost 填 0（RR 中不用）
    qToBigEndian(extMaxSeq, buf + 16);
    qToBigEndian(jitter, buf + 20);
    qToBigEndian(lsr, buf + 24);
    qToBigEndian(dlsr, buf + 28);

    return pkt;
}

// =========================================================================
// 发送端统计
// =========================================================================

void RtcpManager::recordSent(unsigned int ssrc, int bytes, unsigned int rtpTimestamp)
{
    QMutexLocker lock(&m_mutex);
    auto& s = m_senders[ssrc];
    s.packetCount++;
    s.byteCount += static_cast<unsigned int>(bytes);
    s.lastRtpTimestamp = rtpTimestamp;
}

// =========================================================================
// 接收端统计（RFC 3550 第 6.4.1 节：RTP 接收报告的数据来源）
// =========================================================================

void RtcpManager::recordReceived(unsigned int ssrc, unsigned short seq, int bytes,
                                  unsigned int rtpTimestamp, unsigned int recvMs,
                                  unsigned char pt)
{
    QMutexLocker lock(&m_mutex);
    auto& r = m_receivers[ssrc];
#ifdef FEATURE_RTCP_TIMING_FIXES
    const bool resumedAfterVideoLayerPause = pt != PT_OPUS
            && r.hasReceivedFirstPacket
            && recvMs - r.lastRecvTimeMs >= 1000U;
    if (resumedAfterVideoLayerPause) {
        // Sequence numbers keep advancing while the SFU suppresses an
        // unselected simulcast layer. Rebase its RFC3550 interval on resume;
        // the visible interruption is measured by the logical-stream stall
        // detector instead of being misreported as network packet loss.
        r.packetCount = 0;
        r.byteCount = 0;
        r.maxSeq = seq;
        r.baseSeq = seq;
        r.baseSeqSet = true;
        r.cycles = 0;
        r.lastExpected = 0;
        r.lastReceived = 0;
        r.jitter = 0;
        r.hasReceivedFirstPacket = false;
    }
#endif
    r.packetCount++;
    r.byteCount += static_cast<unsigned int>(bytes);

    // 从第一个包的 PT 推断时钟频率：Opus → 48000Hz，其他 → 90000Hz
    if (r.clockRate == 0)
        r.clockRate = (pt == PT_OPUS) ? CLOCK_AUDIO : CLOCK_VIDEO;

    // ---- 扩展序号：16-bit → 32-bit，处理 seq 回绕 ----
    if (!r.baseSeqSet) {
        r.baseSeq    = seq;
        r.maxSeq     = seq;
        r.baseSeqSet = true;
    } else {
        // 当前序号比 maxSeq 小超过半个序号空间 → 发生了一次回绕
        if (static_cast<int>(r.maxSeq - seq) > static_cast<int>(SEQ_WRAP_GAP))
            r.cycles++;
        // 更新历史最大序号
        if (static_cast<unsigned short>(seq) > r.maxSeq
            || static_cast<int>(r.maxSeq - seq) > static_cast<int>(SEQ_WRAP_GAP))
            r.maxSeq = seq;
    }

    // ---- RFC 3550 到达间抖动 ----
    // 公式：J(i) = J(i-1) + (|D(i)| - J(i-1)) / 16
    // 其中 D(i) = 本次传输时间 - 上次传输时间
    // 传输时间 = (到达时刻 - 上次到达时刻) - (RTP ts - 上次 RTP ts)
    if (!r.hasReceivedFirstPacket) {
        // 第一个包：记录基准值，抖动初始化为 0
        r.hasReceivedFirstPacket = true;
        r.lastRtpTimestamp = rtpTimestamp;
        r.lastRecvTimeMs   = recvMs;
        r.jitter = 0;
    } else {
        // 到达间隔（毫秒 → RTP timestamp 单位）
        int arrivalMs = static_cast<int>(recvMs - r.lastRecvTimeMs);
        int arrivalTs = static_cast<int>(
            (static_cast<long long>(arrivalMs) * r.clockRate) / 1000);
        // 传输时间变化 D = 到达间隔 - 发送间隔
        int transit = arrivalTs - static_cast<int>(rtpTimestamp - r.lastRtpTimestamp);
        if (transit < 0) transit = -transit;
        // 指数平滑：J += (|D| - J) / 16
        r.jitter += static_cast<unsigned int>(
            (static_cast<int>(transit) - static_cast<int>(r.jitter)) / JITTER_ALPHA);

        r.lastRtpTimestamp = rtpTimestamp;
        r.lastRecvTimeMs   = recvMs;
    }
}

// =========================================================================
// 流管理
// =========================================================================

void RtcpManager::addLocalStream(unsigned int ssrc, int streamType, int bitrate)
{
    QMutexLocker lock(&m_mutex);
    auto& s = m_senders[ssrc];
    s.streamType     = streamType;
    s.currentBitrate = bitrate;
    s.packetCount    = 0;
    s.byteCount      = 0;
    s.highLossStreak = 0;
    s.lowLossStreak  = 0;
    s.lastLossRate   = -1.0f;
    s.clockRate      = bitrate == 0 ? CLOCK_AUDIO : CLOCK_VIDEO;
    s.lastRemoteJitterMs = -1.0;
    s.lastRttMs      = -1.0;
}

void RtcpManager::removeLocalStream(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_senders.erase(ssrc);
}

void RtcpManager::removeRemoteStream(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_receivers.erase(ssrc);
    m_clockMaps.erase(ssrc);
}

// =========================================================================
// 发送 RTCP 报告
// =========================================================================

void RtcpManager::sendAllSenderReports(SendFunc send)
{
    if (!send) return;

    // 锁内只做容器读取 + 包构建，锁外做 UDP 发送
    std::vector<QByteArray> packets;
    {
        QMutexLocker lock(&m_mutex);
        for (auto& kv : m_senders) {
            auto& s = kv.second;
            if (s.lastRtpTimestamp == 0) continue;  // 还没发过 RTP 包，跳过（避免 SR 携带无效 timestamp）
            packets.push_back(buildSenderReport(kv.first, s.packetCount,
                                                s.byteCount, s.lastRtpTimestamp));
        }
    }

    for (auto& pkt : packets)
        send(reinterpret_cast<const unsigned char*>(pkt.constData()), pkt.size());
}

void RtcpManager::sendAllReceiverReports(unsigned int reporterSsrc, SendFunc send)
{
    if (!send) return;

    struct Item { QByteArray packet; };
    std::vector<Item> reports;
    {
        QMutexLocker lock(&m_mutex);
        for (auto& kv : m_receivers) {
            auto& r = kv.second;
            if (!r.baseSeqSet) continue;

            unsigned int extMaxSeq = r.cycles * SEQ_MODULUS + r.maxSeq;
            unsigned char fracLost = calcFractionLost(r);

            // LSR：取对端 SR 中 NTP 时间戳的中间 32 位（秒的低 16 + 小数的高 16）
            unsigned int lsr = (r.lastSrNtpHigh << 16) | ((r.lastSrNtpLow >> 16) & 0xFFFF);

            // DLSR：收到最后 SR 到现在的延迟，单位 1/65536 秒
            unsigned int dlsr = 0;
            if (r.lastSrRecvMs > 0) {
                unsigned int elapsed = steadyNowMs() - r.lastSrRecvMs;
                dlsr = (elapsed * DLSR_SCALE) / 1000;
            }

            QByteArray pkt = buildReceiverReport(reporterSsrc, kv.first, fracLost,
                                                 extMaxSeq, r.jitter, lsr, dlsr);
            reports.push_back({pkt});

            // 保存本次基准值，供下次 calcFractionLost 算增量丢包
            r.lastExpected = extMaxSeq - r.baseSeq + 1;
            r.lastReceived = r.packetCount;
        }
    }

    for (auto& item : reports)
        send(reinterpret_cast<const unsigned char*>(item.packet.constData()), item.packet.size());
}

// =========================================================================
// 丢包统计（RFC 3550）
// =========================================================================

// 从会话开始算起，预期应收到的总包数 = 扩展最大序号 - 起始序号 + 1
unsigned int RtcpManager::calcExpected(const RecvStats& r)
{
    if (!r.baseSeqSet) return 0;
    return r.cycles * SEQ_MODULUS + r.maxSeq - r.baseSeq + 1;
}

// 增量丢包率（8-bit 定点：0-255 → 0.0-1.0）
// 只算自上次 RR 以来的丢包，反映瞬时网络质量，比累计丢包率灵敏
// 公式：lost_delta / expected_delta × 256
unsigned char RtcpManager::calcFractionLost(const RecvStats& r)
{
    unsigned int expected = calcExpected(r);
    if (expected == 0) return 0;

    // 增量 = 当前累计 - 上次 RR 时保存的基准
    unsigned int expectedDelta = expected - r.lastExpected;
    unsigned int receivedDelta = r.packetCount - r.lastReceived;

    if (expectedDelta == 0 || expectedDelta <= receivedDelta) return 0;

    unsigned int lostDelta = expectedDelta - receivedDelta;
    float frac = static_cast<float>(lostDelta) / static_cast<float>(expectedDelta);
    return static_cast<unsigned char>(frac * 256.0f);
}

// =========================================================================
// 处理收到的 RTCP 包
// =========================================================================

bool RtcpManager::processRtcpPacket(const unsigned char* data, int len, unsigned int recvMs)
{
    if (len < HEADER_MIN) return false;

    unsigned char pt = data[1];
    if (pt != PT_SR && pt != PT_RR) return false;

    unsigned int senderSsrc = qFromBigEndian<quint32>(data + 4);
    QMutexLocker lock(&m_mutex);

    // ---- SR：对端发来的发送统计 ----
    if (pt == PT_SR && len >= SR_BYTES) {
        unsigned int ntpHigh = qFromBigEndian<quint32>(data + 8);
        unsigned int ntpLow  = qFromBigEndian<quint32>(data + 12);
        unsigned int rtpTs   = qFromBigEndian<quint32>(data + 16);

        // 更新远端流的 SR 接收记录（供下次 RR 的 LSR/DLSR 使用）
        auto& r = m_receivers[senderSsrc];   // 不存在则自动创建
        r.lastSrNtpHigh = ntpHigh;
        r.lastSrNtpLow  = ntpLow;
#ifdef FEATURE_RTCP_TIMING_FIXES
        // DLSR is later measured with steadyNowMs(); storing a timestamp from
        // UdpClient's independent QElapsedTimer added its startup offset to
        // every RTT sample (about 4.3 s in the staging baseline).
        r.lastSrRecvMs  = steadyNowMs();
#else
        r.lastSrRecvMs  = recvMs;
#endif

        // 建立时钟映射（clockRate 来自首次 RTP 包的 PT 推断）
        // 如果还没收到 RTP 包，clockRate 为 0，先跳过，等收包后再建
        if (r.clockRate > 0) {
            auto& cm = m_clockMaps[senderSsrc];
            // NTP 64-bit → ms：秒 × 1000 + 小数 × 1000 / 2^32
            cm.senderNtpMs = static_cast<qint64>(ntpHigh) * 1000
                           + (static_cast<qint64>(ntpLow) * 1000 / 0x100000000ULL);
            cm.senderRtpTs     = rtpTs;
            cm.receiverLocalMs = recvMs;
            cm.clockRate       = r.clockRate;
            cm.valid           = true;
        }
        return true;
    }

    // ---- RR：对端反馈的丢包率、抖动与 RTT ----
    if (pt == PT_RR && len >= RR_BYTES) {
        unsigned int  reporteeSsrc = qFromBigEndian<quint32>(data + 8);
        unsigned char fracLost     = data[12];
        unsigned int  jitter       = qFromBigEndian<quint32>(data + 20);
        unsigned int  lsr          = qFromBigEndian<quint32>(data + 24);
        unsigned int  dlsr         = qFromBigEndian<quint32>(data + 28);

        auto it = m_senders.find(reporteeSsrc);
        if (it != m_senders.end()) {
            it->second.lastLossRate = static_cast<float>(fracLost) / 256.0f;
            if (it->second.clockRate > 0) {
                it->second.lastRemoteJitterMs =
                    static_cast<double>(jitter) * 1000.0 / it->second.clockRate;
            }
            // RFC 3550: RTT = A - LSR - DLSR，三者均为 compact NTP。
            // LSR=0 表示对端尚未收到我方 SR，此时 RTT 必须保持缺失。
            if (lsr != 0) {
                const NtpTime now = getCurrentNtp();
                const unsigned int arrival = (now.high << 16) | (now.low >> 16);
                const unsigned int compactRtt = arrival - lsr - dlsr;
                const double rttMs = compactRtt * 1000.0 / DLSR_SCALE;
                // 拒绝由乱序/回绕/恶意字段造成的荒谬样本。
                if (rttMs >= 0.0 && rttMs <= 60000.0)
                    it->second.lastRttMs = rttMs;
            }
        }
        return true;
    }

    return false;
}

// =========================================================================
// 时钟映射：发送端 captureMs → 接收端本地时间
// =========================================================================

qint64 RtcpManager::senderToReceiverMs(unsigned int ssrc, qint64 senderCaptureMs)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_clockMaps.find(ssrc);
    if (it == m_clockMaps.end() || !it->second.valid)
        return -1;

    auto& cm = it->second;
    // SR 时刻的 captureMs = rtpTs / clockRate × 1000
    qint64 srCaptureMs = cm.senderRtpTs * 1000 / cm.clockRate;
    // 当前帧距 SR 时刻的时间偏移
    qint64 deltaMs = senderCaptureMs - srCaptureMs;
    // 接收端本地时间 = SR 到达时刻 + 偏移
    return cm.receiverLocalMs + deltaMs;
}

qint64 RtcpManager::senderToTimelineMs(unsigned int ssrc, qint64 senderCaptureMs)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_clockMaps.find(ssrc);
    if (it == m_clockMaps.end() || !it->second.valid)
        return -1;

    const auto& cm = it->second;
    const qint64 srCaptureMs = cm.senderRtpTs * 1000 / cm.clockRate;
    return cm.senderNtpMs + (senderCaptureMs - srCaptureMs);
}

// =========================================================================
// 抖动查询（timestamp 单位 → ms）
// =========================================================================

int RtcpManager::jitterMs(unsigned int ssrc) const
{
    QMutexLocker lock(&m_mutex);
    auto it = m_receivers.find(ssrc);
    if (it == m_receivers.end() || it->second.clockRate == 0)
        return 0;
    return static_cast<int>(
        static_cast<unsigned long long>(it->second.jitter) * 1000 / it->second.clockRate);
}

RtcpManager::QosSnapshot RtcpManager::qosSnapshot(unsigned int ssrc,
                                                   bool sending) const
{
    QMutexLocker lock(&m_mutex);
    QosSnapshot result;
    if (sending) {
        auto it = m_senders.find(ssrc);
        if (it == m_senders.end()) return result;
        result.lossRate = it->second.lastLossRate;
        result.jitterMs = it->second.lastRemoteJitterMs;
        result.rttMs = it->second.lastRttMs;
        return result;
    }

    auto it = m_receivers.find(ssrc);
    if (it == m_receivers.end() || !it->second.baseSeqSet) return result;
    const RecvStats& receiver = it->second;
    const unsigned int expected = calcExpected(receiver);
    if (expected > 0) {
        const unsigned int lost = expected > receiver.packetCount
                ? expected - receiver.packetCount : 0;
        result.lossRate = static_cast<double>(lost) / expected;
    }
    if (receiver.clockRate > 0 && receiver.hasReceivedFirstPacket) {
        result.jitterMs = static_cast<double>(receiver.jitter) * 1000.0
                / receiver.clockRate;
    }
    return result;
}

// =========================================================================
// AIMD 码率自适应
// =========================================================================

int RtcpManager::maxBitrateFor(int streamType)
{
    return (streamType == STREAM_SCREEN) ? BITRATE_MAX_SCREEN : BITRATE_MAX_CAMERA;
}

int RtcpManager::stepFor(int streamType)
{
    return (streamType == STREAM_SCREEN) ? BITRATE_STEP_SCREEN : BITRATE_STEP_CAMERA;
}

// 每次 RTCP 定时器触发时调用一次，返回一个流的码率调整建议
// 如果所有流都不需要调整，返回 bitrate=0
// 每次只返回一个流的决策 —— 避免同时调多路导致震荡，剩下的下次 tick 再处理
RtcpManager::BitrateDecision RtcpManager::tuneBitrate()
{
    QMutexLocker lock(&m_mutex);

    for (auto& kv : m_senders) {
        unsigned int ssrc = kv.first;
        auto&       s     = kv.second;
        float       loss  = s.lastLossRate;

#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
        // bitrate=0 的音频 SSRC 仍需发送 SR，但不允许参与视频编码码率调节。
        if (s.currentBitrate <= 0) continue;
#endif

        // ---- 还没收到对端 RR 反馈 → 跳过，不盲目调整 ----
        if (loss < 0.0f) continue;

        int maxRate = maxBitrateFor(s.streamType);

        // ---- 丢包率在 2%-5% 中间区域 → 网络稳定，重置计数器，不调 ----
        if (loss >= LOSS_LO && loss <= LOSS_HI) {
            s.highLossStreak = 0;
            s.lowLossStreak  = 0;
            continue;
        }

        // ---- 丢包 > 5% → 乘性降低码率（×0.8）----
        if (loss > LOSS_HI) {
            s.highLossStreak++;
            s.lowLossStreak = 0;
            if (s.highLossStreak < HI_STREAK) continue;

            int newRate = static_cast<int>(s.currentBitrate * DECREASE_FACTOR);
            if (newRate < BITRATE_MIN) newRate = BITRATE_MIN;
            if (newRate > maxRate)    newRate = maxRate;

            s.highLossStreak = 0;
            s.lowLossStreak  = 0;

            if (newRate == s.currentBitrate) continue;   // 已触边界，不需要调

            qDebug() << "[RTCP] 降码率 ssrc=" << ssrc
                     << "loss=" << loss * 100.0f << "%"
                     << s.currentBitrate << "→" << newRate;
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
            // 一份 RR 反馈只允许产生一次决策；等待下一份 RR 再继续 AIMD。
            s.lastLossRate = -1.0f;
#endif
            return {ssrc, newRate};
        }

        // ---- 丢包 < 2% → 加性提高码率（+step）----
        if (loss < LOSS_LO) {
            s.lowLossStreak++;
            s.highLossStreak = 0;
            if (s.lowLossStreak < LO_STREAK) continue;

            int newRate = s.currentBitrate + stepFor(s.streamType);
            if (newRate > maxRate) newRate = maxRate;

            s.highLossStreak = 0;
            s.lowLossStreak  = 0;

            if (newRate == s.currentBitrate) continue;   // 已触边界，不需要调

            qDebug() << "[RTCP] 升码率 ssrc=" << ssrc
                     << "loss=" << loss * 100.0f << "%"
                     << s.currentBitrate << "→" << newRate;
#ifdef FEATURE_RTC_MEDIA_QUALITY_FIXES
            s.lastLossRate = -1.0f;
#endif
            return {ssrc, newRate};
        }
    }

    return {0, 0};
}

// =========================================================================
// 更新码率基准
// =========================================================================

void RtcpManager::updateBitrate(unsigned int ssrc, int bitrate)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_senders.find(ssrc);
    if (it != m_senders.end())
        it->second.currentBitrate = bitrate;
}
