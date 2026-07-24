// asr_service.cpp — 实现

#include "asr_service.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

// ===================================================================
// EnergyVadState
// ===================================================================

EnergyVadState::EnergyVadState(const AsrConfig& cfg)
    : m_cfg(cfg), m_frameSamples(cfg.frameSamples) {}

float EnergyVadState::computeEnergy(const float* frame, int n) const {
    double sum = 0.0;
    for (int i = 0; i < n; ++i)
        sum += static_cast<double>(frame[i]) * frame[i];
    return static_cast<float>(std::sqrt(sum / n));
}

int EnergyVadState::processFrame(const float* frame, int n) {
    if (n == 0) return 0;

    float energy = computeEnergy(frame, n);
    m_smoothedEnergy = m_cfg.energySmoothingAlpha * m_smoothedEnergy
                     + (1.0f - m_cfg.energySmoothingAlpha) * energy;

    ++m_totalFrames;
    bool isSpeech = (energy > m_cfg.speechStartEnergyMultiplier * m_smoothedEnergy);
    int result = 0;

    // 诊断：每 20 帧输出 VAD 状态
    if (m_totalFrames % 20 == 0)
        std::fprintf(stderr, "[VAD] frame=%d energy=%.6f smooth=%.6f speech=%d inSp=%d\n",
                     m_totalFrames, energy, m_smoothedEnergy,
                     isSpeech ? 1 : 0, m_inSpeech ? 1 : 0);

    if (!m_inSpeech) {
        if (isSpeech) {
            ++m_speechFrames;
            if (m_speechFrames >= m_cfg.speechStartFrames) {
                m_inSpeech      = true;
                m_segmentStart  = m_totalFrames - m_speechFrames;
                m_speechFrames  = 0;
                m_silenceFrames = 0;
                result = 1;
                std::fprintf(stderr, "[VAD] speech_start frame=%d\n", m_totalFrames);
            }
        } else {
            m_speechFrames = 0;
        }
    } else {
        m_segmentEnd = m_totalFrames;
        if (!isSpeech) {
            ++m_silenceFrames;
            if (m_silenceFrames >= m_cfg.speechEndFrames) {
                int speechLen = m_segmentEnd - m_segmentStart;
                if (speechLen >= m_cfg.minSpeechFrames) {
                    result = 2;
                    std::fprintf(stderr, "[VAD] speech_end frame=%d len=%d\n",
                                 m_totalFrames, speechLen);
                    // 重置状态，防止下一帧重复触发 speech_end
                    m_inSpeech      = false;
                    m_silenceFrames = 0;
                    m_speechFrames  = 0;
                } else {
                    m_inSpeech = false;
                    std::fprintf(stderr, "[VAD] speech_discard frame=%d len=%d\n",
                                 m_totalFrames, speechLen);
                }
            }
        } else {
            m_silenceFrames = 0;
        }

        float frameDur = (float)m_frameSamples / (float)m_cfg.sampleRate;
        int maxFrames = (int)(15.0f / frameDur);
        if (m_segmentEnd - m_segmentStart >= maxFrames) {
            result = 2;
            m_inSpeech      = false;
            m_silenceFrames = 0;
            m_speechFrames  = 0;
        }
    }
    return result;
}

int EnergyVadState::forceFlush() {
    if (!m_inSpeech) return 0;
    m_segmentEnd = m_totalFrames;
    int speechLen = m_segmentEnd - m_segmentStart;
    m_inSpeech = false;
    return (speechLen >= m_cfg.minSpeechFrames) ? 2 : 0;
}

// ===================================================================
// UserAsrSession
// ===================================================================

UserAsrSession::UserAsrSession(int userId, const AsrConfig& cfg)
    : m_userId(userId), m_cfg(cfg)
    , m_vad(std::make_unique<EnergyVadState>(cfg)) {}

std::vector<float> UserAsrSession::processFrame(const float* frame, int n) {
    int event = m_vad->processFrame(frame, n);

    if (event == 1) {
        m_speechBuffer.clear();
        m_speechBuffer.insert(m_speechBuffer.end(), frame, frame + n);
        return {};
    }

    if (event == 2) {
        m_speechBuffer.insert(m_speechBuffer.end(), frame, frame + n);
        auto segment = std::move(m_speechBuffer);
        m_speechBuffer.clear();
        return segment;
    }

    if (m_vad->inSpeech())
        m_speechBuffer.insert(m_speechBuffer.end(), frame, frame + n);

    return {};
}

std::vector<float> UserAsrSession::forceFlush() {
    int event = m_vad->forceFlush();
    if (event == 2 && !m_speechBuffer.empty()) {
        auto segment = std::move(m_speechBuffer);
        m_speechBuffer.clear();
        return segment;
    }
    return {};
}

void UserAsrSession::reset() {
    m_vad = std::make_unique<EnergyVadState>(m_cfg);
    m_speechBuffer.clear();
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
    recCfg.model_config.num_threads         = 2;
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
        auto seg = it->second->forceFlush();
        if (!seg.empty()) {
            std::lock_guard<std::mutex> qLock(m_queueMutex);
            m_taskQueue.push({userId, std::move(seg), m_cfg.sampleRate});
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

    bool wasInSpeech = it->second->isInSpeech();
    auto segment = it->second->processFrame(pcm, samples);

    // speech_start → 实时反馈
    if (!wasInSpeech && it->second->isInSpeech() && m_callback) {
        AsrResult r;
        r.userId = userId;
        r.text   = "[speech]";
        r.isFinal = false;
        m_callback(r);
    }

    if (segment.empty()) return;

    {
        std::lock_guard<std::mutex> qLock(m_queueMutex);
        if (m_taskQueue.size() >= (size_t)m_cfg.maxQueueSize)
            m_taskQueue.pop();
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
