#include "audio_jitter_buffer.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace {

constexpr int    SEQ_CYCLE      = 65536;  // 16 位 RTP 序号每 65536 归零循环一次
constexpr int    PAUSE_LIMIT_MS = 1000;   // 停顿或时钟跳变超 1 秒，重置抖动计时起点
constexpr double JITTER_WINDOW  = 16.0;   // 滚动平均窗口（15 份旧均值 + 1 份新包抖动）

// RFC 3550 滚动平均：旧均值占 15 份、新包抖动占 1 份，算出最新平均抖动
double averageJitter(double currentMs, double packetJitterMs)
{
    return (currentMs * (JITTER_WINDOW - 1.0) + packetJitterMs) / JITTER_WINDOW;
}

// 按当前平均抖动折算安全缓冲帧数（2 倍余量 + 1 帧底仓）
int jitterToFrames(double jitterMs, int frameMs)
{
    return static_cast<int>(std::ceil((2.0 * jitterMs) / frameMs)) + 1;
}

} // namespace

bool AudioJitterBuffer::init(int sampleRate, int samples, int channels)
{
    if (!m_decoder.init(sampleRate, samples, channels)) {
        m_frameBytes = 0;
        m_frameMs    = 0;
        return false;
    }
    const int frameMs = (samples * 1000) / sampleRate;
    if (frameMs <= 0) return false;
    m_frameBytes = samples * AudioDecoder::SAMPLE_BYTES;
    m_frameMs    = frameMs;
    reset();
    return true;
}

// 算新包 16 位序号 seq 距离当前播放序号 m_playbackSeq 有几帧（自动处理 65535 -> 0 归零）
int AudioJitterBuffer::seqDistance(uint16_t seq) const
{
    int distance = static_cast<int>(seq) - static_cast<int>(m_playbackSeq % SEQ_CYCLE);
    while (distance >  SEQ_CYCLE / 2) distance -= SEQ_CYCLE;
    while (distance < -SEQ_CYCLE / 2) distance += SEQ_CYCLE;
    return distance;
}

// 缓冲超过 MAX_BUFFER_FRAMES（15 帧）时丢弃最老的 1 个包，把最大延迟锁在 300ms 内
void AudioJitterBuffer::dropOldPacket()
{
    if (static_cast<int>(m_packets.size()) <= MAX_BUFFER_FRAMES) return;
    m_packets.erase(m_packets.begin());
    if (m_isBufferReady && m_playbackSeq < m_packets.begin()->first) {
        m_playbackSeq = m_packets.begin()->first;
    }
}

// 根据相邻包到达与采集时间差更新平均抖动；超标时提前调高目标缓冲
void AudioJitterBuffer::updateJitter(qint64 captureMs, qint64 arrivalMs)
{
    if (arrivalMs <= 0 || captureMs <= 0) return;

    // 首次收包、闭麦停顿或时钟大幅跳变（超 1 秒）：直接记为新起点，不做减法
    if (m_lastArrivalMs <= 0
        || std::abs(captureMs - m_lastCaptureMs) > PAUSE_LIMIT_MS
        || std::abs(arrivalMs - m_lastArrivalMs) > PAUSE_LIMIT_MS) {
        m_lastCaptureMs = captureMs;
        m_lastArrivalMs = arrivalMs;
        return;
    }
    // 小乱序旧包不污染最新时间起点
    if (captureMs <= m_lastCaptureMs) return;

    // 本包抖动 = |(本次到达 - 上次到达) - (本次采集 - 上次采集)|
    const double packetJitterMs = static_cast<double>(
        std::abs((arrivalMs - m_lastArrivalMs) - (captureMs - m_lastCaptureMs)));
    m_jitterMs = averageJitter(m_jitterMs, packetJitterMs);

    m_lastCaptureMs = captureMs;
    m_lastArrivalMs = arrivalMs;

    const int safeFrames = jitterToFrames(m_jitterMs, m_frameMs);
    if (safeFrames > m_targetFrames) {
        setTargetUp(safeFrames);
    }
}

// 调高目标缓冲（最高 MAX_TARGET_FRAMES）并清零稳定计数
void AudioJitterBuffer::setTargetUp(int frames)
{
    const int next = std::min(frames, MAX_TARGET_FRAMES);
    if (next > m_targetFrames) {
        m_targetFrames = next;
    }
    m_stableCount = 0;
}

// 连续稳播满 STABLE_FRAME_COUNT（100 帧 = 2 秒）→ 目标缓冲减 1，池中囤积过多则温和丢最老 1 帧降延迟
void AudioJitterBuffer::setTargetDown()
{
    m_stableCount = 0;

    if (m_targetFrames > MIN_TARGET_FRAMES
        && m_targetFrames > jitterToFrames(m_jitterMs, m_frameMs)) {
        --m_targetFrames;
    }

    if (static_cast<int>(m_packets.size()) > m_targetFrames + 1) {
        m_packets.erase(m_packets.begin());
        if (m_playbackSeq < m_packets.begin()->first) {
            m_playbackSeq = m_packets.begin()->first;
        }
    }
}

void AudioJitterBuffer::push(const QByteArray& data, qint64 captureMs, uint16_t seq, qint64 arrivalMs)
{
    if (data.isEmpty() || m_frameBytes <= 0) return;

    // 1. 池子空着且还没攒够（第一次说话 / 闭麦后重新开口）：直接拿这个包当起点
    if (!m_isBufferReady && m_packets.empty()) {
        updateJitter(captureMs, arrivalMs);
        m_playbackSeq  = seq;
        m_packets[seq] = {data, captureMs};
        return;
    }

    // 2. 算新包与当前播放序号的距离；超过 ±100 帧（2 秒，说明重连/切流）则重置重攒
    const int distance = seqDistance(seq);
    if (distance > SEQ_RESET_LIMIT || distance < -SEQ_RESET_LIMIT) {
        reset();
        updateJitter(captureMs, arrivalMs);
        m_playbackSeq  = seq;
        m_packets[seq] = {data, captureMs};
        return;
    }

    updateJitter(captureMs, arrivalMs);

    // 3. 预缓冲已攒够在正常播放中，比当前进度旧的迟到包直接丢弃并调高目标缓冲
    if (m_isBufferReady && distance < 0) {
        setTargetUp(m_targetFrames + 1);
        return;
    }

    // 4. 按连续序号存入有序缓冲池，超上限丢弃最老的 1 个包
    m_packets[m_playbackSeq + distance] = {data, captureMs};
    dropOldPacket();
}

QByteArray AudioJitterBuffer::pop()
{
    if (m_frameBytes <= 0) return {};

    // 预缓冲：先攒够当前目标帧数（m_targetFrames）再从最早序号开始取帧
    if (!m_isBufferReady) {
        if (static_cast<int>(m_packets.size()) < m_targetFrames) {
            return {};
        }
        m_playbackSeq   = m_packets.begin()->first;
        m_isBufferReady = true;
        m_plcCount      = 0;
    }

    auto it = m_packets.find(m_playbackSeq);
    if (it != m_packets.end()) {
        const Packet pkt = std::move(it->second);
        m_packets.erase(it);
        ++m_playbackSeq;

        const QByteArray pcm = m_decoder.decode(pkt.data);
        if (pcm.size() == m_frameBytes) {
            m_playbackMs = pkt.captureMs;
            if (m_plcCount > 0) {
                setTargetUp(m_targetFrames + 1);
                m_plcCount = 0;
            } else if (++m_stableCount >= STABLE_FRAME_COUNT) {
                setTargetDown();
            }
            return pcm;
        }
        m_plcCount = 0;
        return {};
    }

    // 当前序号缺失：在 MAX_PLC_FRAMES（3 帧 = 60ms）内用 Opus PLC 补帧
    if (m_plcCount < MAX_PLC_FRAMES) {
        ++m_plcCount;
        ++m_playbackSeq;
        const QByteArray pcm = m_decoder.decodePlc();
        return (pcm.size() == m_frameBytes) ? pcm : QByteArray();
    }

    // 连续缺包超过上限（闭麦或断流）：退回预缓冲并清空同步时钟，保留可能已到的后续包
    m_isBufferReady = false;
    m_plcCount      = 0;
    m_playbackMs    = 0;
    m_stableCount   = 0;
    return {};
}

void AudioJitterBuffer::reset()
{
    m_packets.clear();
    m_isBufferReady = false;
    m_plcCount      = 0;
    m_playbackMs    = 0;
    m_targetFrames  = DEFAULT_TARGET_FRAMES;
    m_stableCount   = 0;
    m_jitterMs      = 0.0;
    m_lastCaptureMs = 0;
    m_lastArrivalMs = 0;
}
