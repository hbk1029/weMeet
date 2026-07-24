// asr_service.h — 多人并发 ASR 服务核心
//
// 架构：音频回调线程 → per-user VAD 切片 → 任务队列 → 单线程 DecodeWorker
//
// 内存预算（10 人）:
//   CircularBuffer: 10 × 30s × 16000Hz × 4B ≈ 19MB
//   SenseVoice 模型:                   ≈ 937MB
//   总:                                 ≈ 1GB（64 位进程轻松承载）

#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "sherpa-onnx/c-api/cxx-api.h"

namespace cxx = sherpa_onnx::cxx;

// ─── 配置常量 ───────────────────────────────────────────────

struct AsrConfig {
    // SenseVoice 模型路径
    std::string modelPath;

    // 音频参数（客户端已重采样为 16kHz mono）
    int sampleRate = 16000;

    // VAD 参数
    float speechStartEnergyMultiplier = 2.0f;   // 当前帧能量 > 滑动平均 × 倍数 → 语音
    float speechEndEnergyMultiplier   = 1.2f;    // 当前帧能量 < 滑动平均 × 倍数 → 静音
    float energySmoothingAlpha        = 0.95f;    // 滑动平均平滑系数（越大越慢变）
    int   speechStartFrames           = 5;        // 连续 N 帧高能量 → 语音开始（300ms @ 60ms/frame）
    int   speechEndFrames             = 30;       // 连续 N 帧低能量 → 语音结束（600ms 尾静音）
    int   minSpeechFrames             = 15;       // 最小语音段（300ms），短于此丢弃
    int   frameSamples                = 960;      // 每帧样本数 @ 16kHz = 60ms（3×48kHz 抽取后）

    // 缓冲
    float circularBufferSeconds = 30.0f;          // 每用户环形缓冲大小
    int   maxQueueSize           = 20;            // 任务队列最大长度（背压）
};

// ─── 识别结果 ───────────────────────────────────────────────

struct AsrResult {
    int         userId;
    std::string text;
    bool        isFinal;       // final（段结束）vs partial（段内增量，离线模型暂不用）
};

using AsrCallback = std::function<void(const AsrResult&)>;

// ─── 能量 VAD 状态机（每用户独立） ──────────────────────────

class EnergyVadState {
public:
    explicit EnergyVadState(const AsrConfig& cfg);

    // 喂入一帧音频，返回信号：0=无事件, 1=语音开始, 2=语音段截断(需 Decode)
    // 返回 2 时，segmentSamples 指示从头到截断点的样本数
    int  processFrame(const float* frame, int n);

    // 强制截断当前语音段（用于停止/退出）
    int  forceFlush();

    // 获取当前语音段帧号（用于计算采样偏移）
    int  segmentStartFrame() const { return m_segmentStart; }
    int  segmentEndFrame()   const { return m_segmentEnd; }
    bool inSpeech()          const { return m_inSpeech; }

private:
    float computeEnergy(const float* frame, int n) const;

    const AsrConfig& m_cfg;
    int    m_frameSamples;

    // 滑动能量平均
    float  m_smoothedEnergy = 1e-6f;

    // 状态机
    bool   m_inSpeech       = false;
    int    m_speechFrames   = 0;    // 连续语音帧计数
    int    m_silenceFrames  = 0;    // 连续静音帧计数
    int    m_segmentStart   = 0;    // 当前段起始帧号
    int    m_segmentEnd     = 0;    // 当前段结束帧号
    int    m_totalFrames    = 0;    // 总帧数
};

// ─── 用户 ASR 会话 ──────────────────────────────────────────

class UserAsrSession {
public:
    UserAsrSession(int userId, const AsrConfig& cfg);

    int  userId() const { return m_userId; }

    // 音频回调线程调用 — 喂入一帧，返回可能截断的语音段
    std::vector<float> processFrame(const float* frame, int n);

    // 强制截断当前语音段
    std::vector<float> forceFlush();

    bool isInSpeech() const { return m_vad->inSpeech(); }

    void reset();

private:
    int            m_userId;
    const AsrConfig& m_cfg;
    std::unique_ptr<EnergyVadState> m_vad;  // unique_ptr 避免 reference 成员导致赋值删除

    // 当前语音段累积 buffer（仅 speech 期间使用）
    std::vector<float> m_speechBuffer;
    int              m_speechBufferOffset = 0;  // 在总音频流中的起始样本偏移
};

// ─── 待解码任务 ─────────────────────────────────────────────

struct DecodeTask {
    int               userId;
    std::vector<float> pcm;      // 16kHz float PCM
    int               sampleRate;
};

// ─── ASR 总控（线程安全） ────────────────────────────────────

class AsrManager {
public:
    AsrManager(const AsrConfig& cfg, AsrCallback callback);
    ~AsrManager();

    AsrManager(const AsrManager&) = delete;
    AsrManager& operator=(const AsrManager&) = delete;

    // 音频回调线程调用（在 3:1 抽取 → 16kHz float 之后）
    void onAudioData(int userId, const float* pcm, int samples);

    // 用户加入/离开
    void addUser(int userId);
    void removeUser(int userId);

    // 停止服务（等待所有 pending 任务完成）
    void shutdown();

    bool isReady() const { return m_ready; }

private:
    void decodeWorkerLoop();     // 推理线程主循环
    void processTask(const DecodeTask& task);

    AsrConfig   m_cfg;
    AsrCallback m_callback;
    bool        m_ready = false;

    // Sherpa 离线识别器（创建一次，多 Stream 复用）
    std::unique_ptr<cxx::OfflineRecognizer> m_recognizer;

    // 用户会话表（音频回调线程访问，锁保护）
    std::mutex m_sessionsMutex;
    std::unordered_map<int, std::unique_ptr<UserAsrSession>> m_sessions;

    // 任务队列
    std::mutex              m_queueMutex;
    std::condition_variable m_queueCv;
    std::queue<DecodeTask>  m_taskQueue;

    // 推理线程
    std::thread m_workerThread;
    bool        m_running = true;
};
