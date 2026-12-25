#pragma once

#include "audio_decoder.h"
#include <QByteArray>
#include <cstdint>
#include <map>

// 单路远端音频 Jitter Buffer：负责按序缓存、预攒起播、65535 序号回绕、Opus 解码与丢包 PLC
class AudioJitterBuffer
{
public:
    static constexpr int BUFFER_MIN      = 3;      // 预缓冲最少攒 3 帧（60ms）
    static constexpr int BUFFER_MAX      = 15;     // 最多积压 15 帧（300ms）
    static constexpr int MAX_PLC_FRAMES  = 3;      // 连续丢包最多用 PLC 补 3 帧（60ms）
    static constexpr int SEQ_RESET_LIMIT = 100;    // 序号距离超过 100 帧（2 秒）时重置缓冲
    static constexpr int SEQ_CYCLE       = 65536;  // 16 位 RTP 序号每 65536 归零循环一次

    AudioJitterBuffer() = default;
    ~AudioJitterBuffer() = default;
    AudioJitterBuffer(const AudioJitterBuffer&) = delete;
    AudioJitterBuffer& operator=(const AudioJitterBuffer&) = delete;

    bool init(int sampleRate, int samples, int channels = 1);
    void push(const QByteArray& data, qint64 captureMs, uint16_t seq);
    QByteArray pop();
    void reset();
    qint64 getPlaybackMs() const { return m_playbackMs; }

private:
    struct Packet {
        QByteArray data;           // 编码后的 1 帧音频数据（Opus）
        qint64     captureMs = 0;  // 发送端采集时间戳（ms）
    };

    int  seqDistance(uint16_t seq) const;
    void dropOldPacket();

    AudioDecoder              m_decoder;               // 本路专属 Opus 解码器
    int                       m_frameBytes    = 0;     // 1 帧 PCM 字节数（init 时按 samples 计算）
    std::map<int64_t, Packet> m_packets;               // 有序缓冲池（key = 展开后的连续序号）
    bool                      m_isBufferReady = false; // 预缓冲是否已攒够 BUFFER_MIN 帧
    int64_t                   m_playbackSeq   = 0;     // 当前播放到的序号（下一拍要取的序号）
    int                       m_plcCount      = 0;     // 连续 PLC 补帧计数
    qint64                    m_playbackMs    = 0;     // 当前播到的声音时间戳（0 = 暂无或已闭麦）
};
