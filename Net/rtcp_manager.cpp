#include "rtcp_manager.h"
#include "rtp_packeter.h"
#include "byte_order.h"
#include "def.h"
#include <cstring>
#include <QDebug>
#include <chrono>
using namespace std;
using namespace std::chrono;

// ---- 时间工具（chrono，跨平台兼容 MinGW）----

// 获取当前 NTP 时间戳（1900-01-01 起算的 32.32 定点数）
void RtcpManager::getNtpTimestamp(unsigned int& msw, unsigned int& lsw)
{
    auto now = system_clock::now();
    auto us = duration_cast<microseconds>(now.time_since_epoch()).count();
    // NTP epoch (1900-01-01) 与 Unix epoch (1970-01-01) 相差 2208988800 秒
    const unsigned long long NTP_DELTA = 2208988800ULL;
    unsigned long long sec = static_cast<unsigned long long>(us / 1000000) + NTP_DELTA;
    unsigned long long usec = static_cast<unsigned long long>(us % 1000000);
    // 微秒 → 32 位小数部分：frac = usec * 2^32 / 10^6
    unsigned long long frac = (usec << 32) / 1000000ULL;
    msw = static_cast<unsigned int>(sec);
    lsw = static_cast<unsigned int>(frac);
}

// 获取当前毫秒时间戳（用于本地计时，不跨网络）
static unsigned int nowMs()
{
    auto now = steady_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count();
    return static_cast<unsigned int>(ms);
}

RtcpManager::RtcpManager()  {}
RtcpManager::~RtcpManager() {}

// ---- 构建 SR 包（28 字节）----
QByteArray RtcpManager::buildSR(unsigned int ssrc, unsigned int pktCount,
                                 unsigned int octetCount, unsigned int rtpTs)
{
    QByteArray pkt(28, Qt::Uninitialized);
    unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());
    // RTCP common header: V=2, P=0, RC=0
    buf[0] = 0x80;          // V=2, P=0, RC=0
    buf[1] = PT_RTCP_SR;   // PT=200
    writeBE16(buf + 2, 6);  // length = (28/4) - 1 = 6 (32-bit words)
    writeBE32(buf + 4, ssrc);

    // Sender info
    unsigned int ntpMsw, ntpLsw;
    getNtpTimestamp(ntpMsw, ntpLsw);
    writeBE32(buf + 8,  ntpMsw);
    writeBE32(buf + 12, ntpLsw);
    writeBE32(buf + 16, rtpTs);
    writeBE32(buf + 20, pktCount);
    writeBE32(buf + 24, octetCount);

    return pkt;
}

// ---- 构建 RR + 1 report block（32 字节）----
QByteArray RtcpManager::buildRR(unsigned int reporterSsrc, unsigned int reporteeSsrc,
                                 unsigned char fracLost, unsigned int cumLost,
                                 unsigned int extMaxSeq, unsigned int jitter,
                                 unsigned int lsr, unsigned int dlsr)
{
    QByteArray pkt(32, Qt::Uninitialized);
    unsigned char* buf = reinterpret_cast<unsigned char*>(pkt.data());
    // RTCP common header: V=2, P=0, RC=1
    buf[0] = 0x81;          // V=2, P=0, RC=1
    buf[1] = PT_RTCP_RR;   // PT=201
    writeBE16(buf + 2, 7);  // length = (32/4) - 1 = 7
    writeBE32(buf + 4, reporterSsrc);

    // Report block 1
    writeBE32(buf + 8,  reporteeSsrc);
    buf[12] = fracLost;
    // cumulative packets lost: 24-bit
    buf[13] = (cumLost >> 16) & 0xFF;
    buf[14] = (cumLost >> 8) & 0xFF;
    buf[15] = cumLost & 0xFF;
    writeBE32(buf + 16, extMaxSeq);
    writeBE32(buf + 20, jitter);
    writeBE32(buf + 24, lsr);
    writeBE32(buf + 28, dlsr);

    return pkt;
}

// ---- 发送端统计 ----
void RtcpManager::recordSent(unsigned int ssrc, int pktSize, unsigned int rtpTs)
{
    auto& s = m_sendStats[ssrc];
    s.pktCount++;
    s.octetCount += static_cast<unsigned int>(pktSize);
    s.lastRtpTs = rtpTs;
}

// ---- 接收端统计 ----
void RtcpManager::recordReceived(unsigned int ssrc, unsigned short seq, int pktSize,
                                 unsigned int rtpTs, unsigned int recvTimeMs, unsigned char pt)
{
    auto& r = m_recvStats[ssrc];
    r.pktCount++;
    r.octetCount += static_cast<unsigned int>(pktSize);

    // 记录时钟频率（用于后续 RTCP SR 时钟映射）
    if (r.clockRate == 0) {
        r.clockRate = (pt == PT_OPUS) ? 48000 : 90000;
    }

    // 扩展序号（处理回绕）
    if (!r.baseSeqSet) {
        r.baseSeq = seq;
        r.maxSeq = seq;
        r.baseSeqSet = true;
        r.expectedPrior = 0;
        r.receivedPrior = 0;
    } else {
        // 检测回绕：当前序号远小于历史最大值
        if (static_cast<int>(r.maxSeq - seq) > 32768) {
            r.cycles++;
        }
        if (static_cast<unsigned short>(seq) > r.maxSeq ||
            static_cast<int>(r.maxSeq - seq) > 32768) {
            r.maxSeq = seq;
        }
    }

    // 抖动计算（RFC 3550）
    if (r.firstPkt) {
        r.firstPkt = false;
        r.lastRtpTs = rtpTs;
        r.lastRecvTime = recvTimeMs;
        r.jitter = 0;
    } else {
        // 时钟频率：音频 48000Hz，视频 90000Hz
        unsigned int clockRate = (pt == PT_OPUS) ? 48000 : 90000;
        // 到达间隔差（RTP timestamp units）
        int arrival = static_cast<int>(recvTimeMs - r.lastRecvTime);
        // 转换 ms → timestamp units: arrival * clockRate / 1000
        int arrivalTs = static_cast<int>(
            (static_cast<long long>(arrival) * clockRate) / 1000);
        int transit = arrivalTs - static_cast<int>(rtpTs - r.lastRtpTs);
        if (transit < 0) transit = -transit;
        // J(i) = J(i-1) + (|D| - J(i-1)) / 16
        r.jitter = static_cast<unsigned int>(
            r.jitter + (static_cast<int>(transit - r.jitter) / 16));

        r.lastRtpTs = rtpTs;
        r.lastRecvTime = recvTimeMs;
    }
}

// ---- 注册本地流 ----
void RtcpManager::registerLocalStream(unsigned int ssrc, int streamType, int currentBitrate)
{
    auto& s = m_sendStats[ssrc];
    s.streamType = streamType;
    s.currentBitrate = currentBitrate;
    s.pktCount = 0;
    s.octetCount = 0;
    s.consecutiveHiLoss = 0;
    s.consecutiveLoLoss = 0;
    s.lastLossRate = 0.0f;
}

// ---- 注销本地流 ----
void RtcpManager::unregisterLocalStream(unsigned int ssrc)
{
    m_sendStats.erase(ssrc);
}

// ---- 注销远端流 ----
void RtcpManager::unregisterRemoteStream(unsigned int ssrc)
{
    m_recvStats.erase(ssrc);
    m_clockMaps.erase(ssrc);
}

// ---- 发送所有 SR ----
void RtcpManager::sendAllSR(RtcpSendFunc sendFunc)
{
    if (!sendFunc) return;
    for (auto& kv : m_sendStats) {
        unsigned int ssrc = kv.first;
        auto& s = kv.second;
        QByteArray sr = buildSR(ssrc, s.pktCount, s.octetCount, s.lastRtpTs);
        sendFunc(reinterpret_cast<const unsigned char*>(sr.constData()), sr.size());
    }
}

// ---- 发送所有 RR ----
void RtcpManager::sendAllRR(unsigned int reporterSsrc, RtcpSendFunc sendFunc)
{
    if (!sendFunc) return;
    for (auto& kv : m_recvStats) {
        unsigned int ssrc = kv.first;
        auto& r = kv.second;
        if (!r.baseSeqSet) continue;  // 未收到过包，不发送

        unsigned char fracLost = calcFractionLost(r);
        unsigned int cumLost = r.cumLost;
        unsigned int extMaxSeq = r.cycles * 65536u + r.maxSeq;
        unsigned int jitter = r.jitter;
        unsigned int lsr = (r.lastSRNtpMsw << 16) | ((r.lastSRNtpLsw >> 16) & 0xFFFF);
        // DLSR: 从收到最后 SR 到现在的延迟（1/65536 秒单位）
        unsigned int dlsr = 0;
        if (r.lastSRRecvTime > 0) {
            unsigned int elapsedMs = nowMs() - r.lastSRRecvTime;
            dlsr = static_cast<unsigned int>(elapsedMs * 65.536);  // ms → 1/65536 s
        }

        QByteArray rr = buildRR(reporterSsrc, ssrc, fracLost, cumLost,
                                 extMaxSeq, jitter, lsr, dlsr);

        // 更新 prior 计数（用于下一次计算增量丢包）
        r.expectedPrior = extMaxSeq - r.baseSeq + 1;
        r.receivedPrior = r.pktCount;

        sendFunc(reinterpret_cast<const unsigned char*>(rr.constData()), rr.size());
    }
}

// ---- 预期的总包数 ----
unsigned int RtcpManager::expectedPackets(const RtcpRecvStats& stats)
{
    if (!stats.baseSeqSet) return 0;
    unsigned int extMax = stats.cycles * 65536u + stats.maxSeq;
    return extMax - stats.baseSeq + 1;
}

// ---- 计算丢包率 ----
float RtcpManager::calcLossRate(const RtcpRecvStats& stats)
{
    unsigned int expected = expectedPackets(stats);
    if (expected == 0) return 0.0f;
    if (expected <= stats.pktCount) return 0.0f;
    return static_cast<float>(expected - stats.pktCount) / static_cast<float>(expected);
}

// ---- fraction lost（8 位定点，0-255 映射到 0.0-1.0）----
unsigned char RtcpManager::calcFractionLost(const RtcpRecvStats& stats)
{
    unsigned int expected = expectedPackets(stats);
    if (expected == 0) return 0;
    // 增量：自上次报告以来的丢包
    unsigned int expectedDelta = expected - stats.expectedPrior;
    unsigned int receivedDelta = stats.pktCount - stats.receivedPrior;
    if (expectedDelta == 0 || expectedDelta <= receivedDelta) return 0;
    unsigned int lostDelta = expectedDelta - receivedDelta;
    float frac = static_cast<float>(lostDelta) / static_cast<float>(expectedDelta);
    unsigned char val = static_cast<unsigned char>(frac * 256.0f);
    return val;
}

// ---- 处理收到的 RTCP 包 ----
bool RtcpManager::handleRtcp(const unsigned char* data, int len, unsigned int recvTimeMs)
{
    if (len < 8) return false;

    // 读取 RTCP 头
    unsigned char pt = data[1] & 0x7F;
    if (pt != PT_RTCP_SR && pt != PT_RTCP_RR) return false;

    unsigned int senderSsrc = readBE32(data + 4);

    if (pt == PT_RTCP_SR && len >= 28) {
        // 解析 SR：记录发送者的 NTP 时间戳，用于 RR 的 LSR/DLSR 计算 + 时钟映射
        unsigned int ntpMsw = readBE32(data + 8);
        unsigned int ntpLsw = readBE32(data + 12);
        unsigned int rtpTs  = readBE32(data + 16);  // SR 中与 NTP 对应的 RTP 时间戳

        // 更新该远端流的 LSR 信息（首次收到 SR 时预创建条目）
        auto it = m_recvStats.find(senderSsrc);
        if (it == m_recvStats.end()) {
            it = m_recvStats.emplace(senderSsrc, RtcpRecvStats{}).first;
        }
        it->second.lastSRNtpMsw = ntpMsw;
        it->second.lastSRNtpLsw = ntpLsw;
        it->second.lastSRRecvTime = recvTimeMs;

        // 建立/更新时钟映射（即使 clockRate 尚未确定也先建映射，等首包到达后 clockRate 就有值了）
        if (it->second.clockRate > 0) {
            auto& cm = m_clockMaps[senderSsrc];
            cm.senderNtpMs = static_cast<qint64>(ntpMsw) * 1000
                           + (static_cast<qint64>(ntpLsw) * 1000 / 0x100000000ULL);
            cm.senderRtpTs = rtpTs;
            cm.receiverLocalMs = recvTimeMs;
            cm.clockRate = it->second.clockRate;
            cm.valid = true;
        }
        return true;
    }

    if (pt == PT_RTCP_RR && len >= 32) {
        // 解析 RR report block
        unsigned int ssrc2 = readBE32(data + 8);      // 被报告的 SSRC
        unsigned char fracLost = data[12];
        unsigned int cumLost = (static_cast<unsigned int>(data[13] & 0xFF) << 16)
                             | (static_cast<unsigned int>(data[14] & 0xFF) << 8)
                             | (data[15] & 0xFF);

        // 更新对应本地流的丢包率（用于 AIMD 决策，但决策在 checkAdaptation 中）
        // 这里只存储信息
        auto it = m_sendStats.find(ssrc2);
        if (it != m_sendStats.end()) {
            it->second.lastLossRate = static_cast<float>(fracLost) / 256.0f;
            // 对比预期的丢包率做 AIMD
        }

        (void)cumLost;  // 暂时复用 fracLost
        return true;
    }

    return false;
}

// ---- 时钟映射：发送端 captureMs → 接收端本地时间 ----
qint64 RtcpManager::senderToReceiverMs(unsigned int ssrc, qint64 senderCaptureMs)
{
    auto it = m_clockMaps.find(ssrc);
    if (it == m_clockMaps.end() || !it->second.valid)
        return -1;

    auto& cm = it->second;
    // SR 时刻的发送端 captureMs = srRtpTs / clockRate * 1000
    qint64 srSenderMs = cm.senderRtpTs * 1000 / cm.clockRate;
    // senderCaptureMs 相对于 SR 时刻的偏移
    qint64 deltaMs = senderCaptureMs - srSenderMs;
    // 接收端本地时间 = 收到 SR 时的本地时间 + 发送端时间偏移
    return cm.receiverLocalMs + deltaMs;
}

// ---- 接收抖动（ms）----
int RtcpManager::jitterMs(unsigned int ssrc) const
{
    auto it = m_recvStats.find(ssrc);
    if (it == m_recvStats.end() || it->second.clockRate == 0)
        return 0;
    return static_cast<int>(it->second.jitter * 1000ULL / it->second.clockRate);
}

// ---- AIMD 流类型参数映射 ----
int RtcpManager::getMaxBitrate(int streamType) {
    return (streamType == RTCP_STREAM_SCREEN)
        ? RTCP_ADAPT_MAX_SCREEN_BITRATE : RTCP_ADAPT_MAX_CAMERA_BITRATE;
}

int RtcpManager::getIncreaseStep(int streamType) {
    return (streamType == RTCP_STREAM_SCREEN)
        ? RTCP_ADAPT_SCREEN_STEP : RTCP_ADAPT_CAMERA_STEP;
}

// ---- AIMD 自适应决策 ----
RtcpManager::AdaptDecision RtcpManager::checkAdaptation(unsigned int remoteSsrc)
{
    (void)remoteSsrc;
    AdaptDecision dec = {0, 0};

    for (auto& kv : m_sendStats) {
        unsigned int ssrc = kv.first;
        auto& s = kv.second;
        float lossRate = s.lastLossRate;
        int newRate = 0;
        bool shouldAdjust = false;

        // 尚未收到对方 RR 反馈，维持初始码率不变，避免盲目增大导致更多分片丢包
        if (lossRate < 0.0f) continue;

        if (lossRate > RTCP_ADAPT_LOSS_THRESHOLD_HI) {
            s.consecutiveHiLoss++;
            s.consecutiveLoLoss = 0;
            if (s.consecutiveHiLoss >= RTCP_ADAPT_HI_CONSECUTIVE) {
                newRate = static_cast<int>(s.currentBitrate * RTCP_ADAPT_DECREASE_FACTOR);
                int maxRate = getMaxBitrate(s.streamType);
                if (newRate < RTCP_ADAPT_MIN_BITRATE) newRate = RTCP_ADAPT_MIN_BITRATE;
                if (newRate > maxRate) newRate = maxRate;
                shouldAdjust = true;
            }
        } else if (lossRate < RTCP_ADAPT_LOSS_THRESHOLD_LO && lossRate >= 0.0f) {
            s.consecutiveLoLoss++;
            s.consecutiveHiLoss = 0;
            if (s.consecutiveLoLoss >= RTCP_ADAPT_LO_CONSECUTIVE) {
                newRate = s.currentBitrate + getIncreaseStep(s.streamType);
                int maxRate = getMaxBitrate(s.streamType);
                if (newRate > maxRate) newRate = maxRate;
                shouldAdjust = true;
            }
        } else {
            s.consecutiveHiLoss = 0;
            s.consecutiveLoLoss = 0;
        }

        if (shouldAdjust && newRate != s.currentBitrate) {
            dec.ssrc = ssrc;
            dec.recommendedBitrate = newRate;
            s.consecutiveHiLoss = 0;
            s.consecutiveLoLoss = 0;
            qDebug() << "[RTCP_ADAPT] ssrc=" << ssrc
                     << "loss=" << lossRate * 100.0f << "% bitrate"
                     << s.currentBitrate << "→" << newRate;
            return dec;
        }
        if (shouldAdjust) {
            s.consecutiveHiLoss = 0;
            s.consecutiveLoLoss = 0;
        }
    }

    return dec;
}

// ---- 更新当前码率 ----
void RtcpManager::updateLocalBitrate(unsigned int ssrc, int bitrate)
{
    auto it = m_sendStats.find(ssrc);
    if (it != m_sendStats.end()) {
        it->second.currentBitrate = bitrate;
    }
}
