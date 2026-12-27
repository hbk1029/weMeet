#pragma once

#include "audio_decoder.h"
#include <QByteArray>
#include <cstdint>
#include <map>

// 单路远端音频自适应 Jitter Buffer：按序缓存、动态目标缓冲（40~160ms）、65535 回绕、Opus 解码与 PLC
class AudioJitterBuffer
{
public:
    // 自适应缓冲目标范围（按网络抖动在 40~160ms 之间动态伸缩）
    static constexpr int MIN_TARGET_FRAMES     = 2;    // 下限 2 帧（40ms，好网低延迟）
    static constexpr int DEFAULT_TARGET_FRAMES = 3;    // 初始 3 帧（60ms）
    static constexpr int MAX_TARGET_FRAMES     = 8;    // 上限 8 帧（160ms，弱网抗抖动）
    static constexpr int STABLE_FRAME_COUNT    = 100;  // 连续稳播满 100 帧（2 秒）允许降 1 帧水位

    // 缓冲池容量与丢包补帧
    static constexpr int MAX_BUFFER_FRAMES     = 15;   // 最多积压 15 帧（300ms），超限丢最老包
    static constexpr int MAX_PLC_FRAMES        = 3;    // 连续缺包最多用 Opus PLC 补 3 帧（60ms）

    // 重连与切流保护
    static constexpr int SEQ_RESET_LIMIT       = 100;  // 序号跳空超过 ±100 帧（2 秒）时重置缓冲

    AudioJitterBuffer() = default;
    ~AudioJitterBuffer() = default;
    AudioJitterBuffer(const AudioJitterBuffer&) = delete;
    AudioJitterBuffer& operator=(const AudioJitterBuffer&) = delete;

    bool init(int sampleRate, int samples, int channels = 1);
    void push(const QByteArray& data, qint64 captureMs, uint16_t seq, qint64 arrivalMs);
    QByteArray pop();
    void reset();
    qint64 getPlaybackMs() const { return m_playbackMs; }
    int    getTargetFrames() const { return m_targetFrames; }

private:
    struct Packet {
        QByteArray data;           // 编码后的 1 帧音频数据（Opus）
        qint64     captureMs = 0;  // 发送端采集时间戳（ms）
    };

    int  seqDistance(uint16_t seq) const;
    void dropOldPacket();
    void updateJitter(qint64 captureMs, qint64 arrivalMs);
    void setTargetUp(int frames);
    void setTargetDown();

    // 基础解码与有序缓冲池
    AudioDecoder              m_decoder;               // 本路专属 Opus 解码器
    int                       m_frameBytes    = 0;     // 1 帧 PCM 字节数（init 时按 samples 计算）
    int                       m_frameMs       = 0;     // 1 帧音频时长 ms（init 时按 samples/sampleRate 计算）
    std::map<int64_t, Packet> m_packets;               // 有序缓冲池（key = 展开后的连续序号）
    bool                      m_isBufferReady = false; // 预缓冲是否已攒够当前目标帧数
    int64_t                   m_playbackSeq   = 0;     // 当前播放到的序号（下一拍要取的序号）
    int                       m_plcCount      = 0;     // 连续 PLC 补帧计数
    qint64                    m_playbackMs    = 0;     // 当前播到的声音时间戳（0 = 暂无或已闭麦）

    // 自适应抖动与水位控制
    int                       m_targetFrames  = DEFAULT_TARGET_FRAMES; // 当前目标缓冲帧数（2~8）
    int                       m_stableCount   = 0;     // 连续稳播帧计数（满 STABLE_FRAME_COUNT 降水位）
    double                    m_jitterMs      = 0.0;   // 最近平均到达抖动（ms）
    qint64                    m_lastCaptureMs = 0;     // 上一有序包的采集时间（ms）
    qint64                    m_lastArrivalMs = 0;     // 上一有序包的到达时间（ms）
};
