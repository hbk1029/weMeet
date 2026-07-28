// asr_service.h — 多人并发 ASR 服务核心
//
// 架构：音频回调线程 → per-user Silero VAD 切片 → 任务队列 → 单线程 DecodeWorker
//
// 内存预算:
//   SenseVoice 模型:  ≈ 937MB
//   Silero VAD 模型:  ≈ 2MB (内置)
//   进程:              64 位轻松承载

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

    // Silero VAD 模型路径（由 main.cpp 从 SenseVoice 同目录派生）
    std::string sileroVadModel;

    // 音频参数（客户端已重采样为 16kHz mono）
    int sampleRate = 16000;

    // ── Silero VAD 参数 ──
    float sileroVadThreshold          = 0.5f;    // 语音概率阈值（越高越保守）
    float sileroVadMinSilenceDuration = 0.5f;     // 尾静音最短时长（秒），控制切句粒度
    float sileroVadMinSpeechDuration  = 0.25f;    // 最短语音时长（秒），过滤短噪音
    float sileroVadMaxSpeechDuration  = 20.0f;    // 最长语音时长（秒），超时强制截断
    float vadBufferSeconds            = 60.0f;    // VAD 内部环形缓冲大小（秒）

    int   maxQueueSize           = 20;            // 任务队列最大长度（背压）
};

// ─── 识别结果 ───────────────────────────────────────────────

struct AsrResult {
    int         userId;
    std::string text;
    bool        isFinal;       // final（段结束）vs partial（段内增量，离线模型暂不用）
};

using AsrCallback = std::function<void(const AsrResult&)>;

// ─── 用户 ASR 会话 ──────────────────────────────────────────

class UserAsrSession {
public:
    UserAsrSession(int userId, const AsrConfig& cfg);

    int  userId() const { return m_userId; }

    // 音频回调线程调用 — 喂入一帧，返回可能截断的语音段
    std::vector<float> processFrame(const float* frame, int n);

    // 强制截断当前语音段（Flush 可能产生多个段，全部返回）
    std::vector<std::vector<float>> forceFlush();

    void reset();

private:
    int                  m_userId;
    const AsrConfig&     m_cfg;
    cxx::VoiceActivityDetector m_vad;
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
