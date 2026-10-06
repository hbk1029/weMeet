#ifndef SYNCER_H
#define SYNCER_H

#include <functional>
#include <map>
#include <QtGlobal>
#include "network/rtcp_manager.h"

class AVSyncer {
public:
    enum Action { Render, Enqueue, Drop };

    static constexpr int WINDOW_CAMERA_MS = 200;
    static constexpr int WINDOW_SCREEN_MS  = 250;
    static constexpr int DROP_IDR_THRESHOLD = 3;
    static constexpr int AUDIO_STALL_FRAMES = 15;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    static constexpr int IDR_REQUEST_COOLDOWN_MS = 2000;
#endif
#ifdef FEATURE_RTCP_TIMING_FIXES
    // A/V correction must never turn into a multi-second video freeze. If a
    // stable out-of-window offset cannot be corrected quickly, preserve video
    // liveness until the clocks naturally return to the sync window.
    static constexpr int MAX_CONTINUOUS_CORRECTION_MS = 500;
#endif

    void setAudioClock(std::function<qint64()> clock)        { m_audioClock = clock; }
    void setBufferTime(std::function<qint64()> getBufMs)    { m_getBufMs = getBufMs; }
    void setRtcpManager(RtcpManager* rtcp)                   { m_pRtcp = rtcp; }
    void setIdrCallback(std::function<void(unsigned int ssrc, bool isScreen)> cb) { m_idrCb = cb; }

    Action decide(unsigned int videoSsrc, unsigned int audioSsrc,
                  qint64 captureMs, bool isScreen);
    void resetDrops(unsigned int videoSsrc);

private:
    std::function<qint64()> m_audioClock;
    std::function<qint64()> m_getBufMs;
    RtcpManager* m_pRtcp = nullptr;
    std::function<void(unsigned int, bool)> m_idrCb;
    std::map<unsigned int, int> m_consecutiveDrops;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // Keep cooldowns independent for each real video SSRC and media kind.
    std::map<quint64, qint64> m_lastIdrRequestCaptureMs;
#endif
#ifdef FEATURE_RTCP_TIMING_FIXES
    std::map<unsigned int, qint64> m_outOfWindowSinceMs;
    std::map<unsigned int, int> m_outOfWindowDirection;
    std::map<unsigned int, bool> m_syncBypassed;
#endif
    qint64 m_lastAudioTime = 0;
    int m_audioStallCount = 0;
};

// decide() 的实现在头文件中（inline），因为只被一个 .cpp 包含：

inline AVSyncer::Action AVSyncer::decide(unsigned int videoSsrc, unsigned int audioSsrc,
                                     qint64 captureMs, bool isScreen)
{
    // 无时间戳 → 直接渲染
    if (captureMs == 0)
        return Render;

    // 无音频时钟 → 直接渲染
    if (!m_audioClock)
        return Render;
    qint64 audioTime = m_audioClock();
    if (audioTime == 0)
        return Render;

    // 音频停滞检测：连续 N 帧时钟不前进 → 暂停同步（放行渲染）
    if (audioTime == m_lastAudioTime) {
        if (++m_audioStallCount >= AUDIO_STALL_FRAMES)
            return Render;
    } else {
        m_audioStallCount = 0;
        m_lastAudioTime = audioTime;
    }

    int window = isScreen ? WINDOW_SCREEN_MS : WINDOW_CAMERA_MS;
#ifndef FEATURE_RTCP_TIMING_FIXES
    qint64 bufMs = m_getBufMs ? m_getBufMs() : 0;
#endif
    qint64 offset;

#ifdef FEATURE_RTCP_TIMING_FIXES
    // The protocol stamps audio, camera and screen frames from the same sender
    // session QElapsedTimer. That capture clock is therefore the authoritative
    // cross-media timeline. SR arrival times cannot be used here: the current
    // sender report pairs its send-time NTP value with the last packet's RTP
    // timestamp, so independent streams can appear to jump around as reports
    // and packets are scheduled. RTCP remains authoritative for loss/RTT/
    // jitter, but not for relative timestamps that already share one clock.
    Q_UNUSED(audioSsrc);
    offset = captureMs - audioTime;
#else
    // Legacy mapping path retained behind FEATURE_RTCP_TIMING_FIXES.
    if (m_pRtcp && audioSsrc && videoSsrc) {
        qint64 audioArrival = m_pRtcp->senderToReceiverMs(audioSsrc, audioTime);
        qint64 videoArrival = m_pRtcp->senderToReceiverMs(videoSsrc, captureMs);
        if (audioArrival >= 0 && videoArrival >= 0) {
            offset = videoArrival - audioArrival;
        } else {
            // NTP 未就绪 → 回退发送端时钟域，以"音频接收前沿"（当前播放位置 + 缓冲深度）为中心
            offset = captureMs - (audioTime + bufMs);
        }
    } else {
        offset = captureMs - (audioTime + bufMs);
    }
#endif

    // |offset| ≤ window → 渲染
    if (offset >= -window && offset <= window) {
        m_consecutiveDrops[videoSsrc] = 0;
#ifdef FEATURE_RTCP_TIMING_FIXES
        m_outOfWindowSinceMs.erase(videoSsrc);
        m_outOfWindowDirection.erase(videoSsrc);
        m_syncBypassed.erase(videoSsrc);
#endif
        return Render;
    }

#ifdef FEATURE_RTCP_TIMING_FIXES
    const int direction = offset > window ? 1 : -1;
    if (m_syncBypassed[videoSsrc])
        return Render;
    auto sinceIt = m_outOfWindowSinceMs.find(videoSsrc);
    if (sinceIt == m_outOfWindowSinceMs.end()
            || m_outOfWindowDirection[videoSsrc] != direction
            || captureMs < sinceIt->second) {
        m_outOfWindowSinceMs[videoSsrc] = captureMs;
        m_outOfWindowDirection[videoSsrc] = direction;
    } else if (captureMs - sinceIt->second >= MAX_CONTINUOUS_CORRECTION_MS) {
        m_syncBypassed[videoSsrc] = true;
        m_consecutiveDrops[videoSsrc] = 0;
        return Render;
    }
#endif

    // offset > window → 超前，暂存等音频追上
    if (offset > window)
        return Enqueue;

    // offset < -window → 落后，丢弃
    int& drops = m_consecutiveDrops[videoSsrc];
    drops++;
    if (drops >= DROP_IDR_THRESHOLD && m_idrCb) {
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
        const quint64 requestKey = (static_cast<quint64>(videoSsrc) << 1)
                | (isScreen ? 1u : 0u);
        qint64& lastRequestMs = m_lastIdrRequestCaptureMs[requestKey];
        if (lastRequestMs <= 0
                || captureMs - lastRequestMs >= IDR_REQUEST_COOLDOWN_MS) {
            m_idrCb(videoSsrc, isScreen);
            lastRequestMs = captureMs;
        }
#else
        m_idrCb(videoSsrc, isScreen);
#endif
        drops = 0;
    }
    return Drop;
}

inline void AVSyncer::resetDrops(unsigned int videoSsrc)
{
    m_consecutiveDrops.erase(videoSsrc);
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_lastIdrRequestCaptureMs.erase(static_cast<quint64>(videoSsrc) << 1);
    m_lastIdrRequestCaptureMs.erase((static_cast<quint64>(videoSsrc) << 1) | 1u);
#endif
#ifdef FEATURE_RTCP_TIMING_FIXES
    m_outOfWindowSinceMs.erase(videoSsrc);
    m_outOfWindowDirection.erase(videoSsrc);
    m_syncBypassed.erase(videoSsrc);
#endif
}

#endif // SYNCER_H
