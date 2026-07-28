// asr_service.cpp — 实现：Silero VAD + SenseVoice 离线识别

#include "asr_service.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

// ===================================================================
// UserAsrSession — Silero VAD 驱动
// ===================================================================

static cxx::VoiceActivityDetector makeVad(const AsrConfig& cfg) {
    cxx::VadModelConfig vadCfg;
    vadCfg.silero_vad.model              = cfg.sileroVadModel;
    vadCfg.silero_vad.threshold          = cfg.sileroVadThreshold;
    vadCfg.silero_vad.min_silence_duration = cfg.sileroVadMinSilenceDuration;
    vadCfg.silero_vad.min_speech_duration  = cfg.sileroVadMinSpeechDuration;
    vadCfg.silero_vad.max_speech_duration  = cfg.sileroVadMaxSpeechDuration;
    vadCfg.sample_rate                   = cfg.sampleRate;
    vadCfg.num_threads                   = 1;
    vadCfg.provider                      = "cpu";
    return cxx::VoiceActivityDetector::Create(vadCfg, cfg.vadBufferSeconds);
}

UserAsrSession::UserAsrSession(int userId, const AsrConfig& cfg)
    : m_userId(userId), m_cfg(cfg)
    , m_vad(makeVad(cfg)) {}

std::vector<float> UserAsrSession::processFrame(const float* frame, int n) {
    // 喂入 Silero VAD（内部维护缓冲 + 神经网络状态）
    m_vad.AcceptWaveform(frame, n);

    // 消费 VAD 检测到的完整语音段（SpeechSegment.samples 已含完整 PCM）
    if (m_vad.IsEmpty()) return {};

    cxx::SpeechSegment seg = m_vad.Front();
    m_vad.Pop();
    return std::move(seg.samples);
}

std::vector<std::vector<float>> UserAsrSession::forceFlush() {
    m_vad.Flush();
    std::vector<std::vector<float>> segments;
    while (!m_vad.IsEmpty()) {
        cxx::SpeechSegment seg = m_vad.Front();
        m_vad.Pop();
        segments.push_back(std::move(seg.samples));
    }
    return segments;
}

void UserAsrSession::reset() {
    m_vad.Reset();
}

// ===================================================================
// AsrManager
// ===================================================================

AsrManager::AsrManager(const AsrConfig& cfg, AsrCallback callback)
    : m_cfg(cfg), m_callback(std::move(callback)) {

    // 从模型路径推导 tokens 路径（同目录下 tokens.txt）
    std::string modelDir = cfg.modelPath.substr(0, cfg.modelPath.find_last_of("/\\"));
    std::string tokensPath = modelDir + "/tokens.txt";

    cxx::OfflineRecognizerConfig recCfg;
    recCfg.model_config.sense_voice.model   = cfg.modelPath;
    recCfg.model_config.sense_voice.use_itn = true;
    recCfg.model_config.tokens              = tokensPath;
    recCfg.model_config.num_threads         = 4;
    recCfg.model_config.provider            = "cpu";

    std::fprintf(stderr, "[AsrManager] loading model: %s\n", cfg.modelPath.c_str());
    m_recognizer.reset(new cxx::OfflineRecognizer(
        cxx::OfflineRecognizer::Create(recCfg)));
    m_ready = true;
    std::fprintf(stderr, "[AsrManager] model loaded, ready\n");

    m_workerThread = std::thread(&AsrManager::decodeWorkerLoop, this);
}

AsrManager::~AsrManager() { shutdown(); }

void AsrManager::addUser(int userId) {
    std::lock_guard<std::mutex> lock(m_sessionsMutex);
    m_sessions[userId] = std::make_unique<UserAsrSession>(userId, m_cfg);
}

void AsrManager::removeUser(int userId) {
    std::lock_guard<std::mutex> lock(m_sessionsMutex);
    auto it = m_sessions.find(userId);
    if (it != m_sessions.end()) {
        auto segments = it->second->forceFlush();  // 返回全部待识别段
        if (!segments.empty()) {
            std::lock_guard<std::mutex> qLock(m_queueMutex);
            for (auto& seg : segments) {
                if (!seg.empty())
                    m_taskQueue.push({userId, std::move(seg), m_cfg.sampleRate});
            }
            m_queueCv.notify_one();
        }
        m_sessions.erase(it);
    }
}

void AsrManager::shutdown() {
    if (!m_running) return;
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_running = false;
    }
    m_queueCv.notify_one();
    if (m_workerThread.joinable()) m_workerThread.join();
    std::lock_guard<std::mutex> lock(m_sessionsMutex);
    m_sessions.clear();
}

void AsrManager::onAudioData(int userId, const float* pcm, int samples) {
    if (!m_ready || samples <= 0) return;

    std::lock_guard<std::mutex> lock(m_sessionsMutex);
    auto it = m_sessions.find(userId);
    if (it == m_sessions.end()) return;

    auto segment = it->second->processFrame(pcm, samples);

    if (segment.empty()) return;

    {
        std::lock_guard<std::mutex> qLock(m_queueMutex);
        if (m_taskQueue.size() >= (size_t)m_cfg.maxQueueSize) {
            std::fprintf(stderr, "[AsrManager] 任务队列满(%d)，丢弃最旧段\n",
                         m_cfg.maxQueueSize);
            m_taskQueue.pop();
        }
        m_taskQueue.push({userId, std::move(segment), m_cfg.sampleRate});
    }
    m_queueCv.notify_one();
}

// ─── Decode Worker ─────────────────────────────────────────

void AsrManager::decodeWorkerLoop() {
    while (true) {
        DecodeTask task;
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            m_queueCv.wait(lock, [this]() {
                return !m_taskQueue.empty() || !m_running;
            });
            if (!m_running && m_taskQueue.empty()) break;
            task = std::move(m_taskQueue.front());
            m_taskQueue.pop();
        }
        processTask(task);
    }
}

void AsrManager::processTask(const DecodeTask& task) {
    auto stream = m_recognizer->CreateStream();
    stream.AcceptWaveform(task.sampleRate, task.pcm.data(),
                          static_cast<int32_t>(task.pcm.size()));
    m_recognizer->Decode(&stream);
    auto result = m_recognizer->GetResult(&stream);

    if (result.text.empty()) return;

    if (m_callback) {
        AsrResult r;
        r.userId  = task.userId;
        r.text    = result.text;
        r.isFinal = true;
        m_callback(r);
    }
}
