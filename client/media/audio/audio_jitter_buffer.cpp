#include "audio_jitter_buffer.h"
#include <utility>

bool AudioJitterBuffer::init(int sampleRate, int samples, int channels)
{
    if (!m_decoder.init(sampleRate, samples, channels)) {
        m_frameBytes = 0;
        return false;
    }
    m_frameBytes = samples * AudioDecoder::SAMPLE_BYTES;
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

// 缓冲超过 BUFFER_MAX（15 帧）时丢弃最老的 1 个包，把最大延迟锁在 300ms 内
void AudioJitterBuffer::dropOldPacket()
{
    if (static_cast<int>(m_packets.size()) <= BUFFER_MAX) return;
    m_packets.erase(m_packets.begin());
    if (m_isBufferReady && m_playbackSeq < m_packets.begin()->first) {
        m_playbackSeq = m_packets.begin()->first;
    }
}

void AudioJitterBuffer::push(const QByteArray& data, qint64 captureMs, uint16_t seq)
{
    if (data.isEmpty() || m_frameBytes <= 0) return;

    // 1. 池子空着且还没攒够（第一次说话 / 闭麦后重新开口）：直接拿这个包当起点
    if (!m_isBufferReady && m_packets.empty()) {
        m_playbackSeq  = seq;
        m_packets[seq] = {data, captureMs};
        return;
    }

    // 2. 算新包与当前播放序号的距离；超过 ±100 帧（2 秒，说明重连/切流）则重置重攒
    const int distance = seqDistance(seq);
    if (distance > SEQ_RESET_LIMIT || distance < -SEQ_RESET_LIMIT) {
        reset();
        m_playbackSeq  = seq;
        m_packets[seq] = {data, captureMs};
        return;
    }

    // 3. 预缓冲已攒够在正常播放中，比当前进度旧的迟到包直接丢弃
    if (m_isBufferReady && distance < 0) {
        return;
    }

    // 4. 按连续序号存入有序缓冲池，超上限丢弃最老的 1 个包
    m_packets[m_playbackSeq + distance] = {data, captureMs};
    dropOldPacket();
}

QByteArray AudioJitterBuffer::pop()
{
    if (m_frameBytes <= 0) return {};

    // 预缓冲：先攒够 BUFFER_MIN（3 帧）再从最早序号开始取帧
    if (!m_isBufferReady) {
        if (static_cast<int>(m_packets.size()) < BUFFER_MIN) {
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
        m_plcCount = 0;

        const QByteArray pcm = m_decoder.decode(pkt.data);
        if (pcm.size() == m_frameBytes) {
            m_playbackMs = pkt.captureMs;
            return pcm;
        }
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
    return {};
}

void AudioJitterBuffer::reset()
{
    m_packets.clear();
    m_isBufferReady = false;
    m_plcCount      = 0;
    m_playbackMs    = 0;
}
