#include "av_sync.h"
#include "network/rtcp/rtcp_manager.h"
#include <utility>

AVSync::Action AVSync::decide(unsigned int videoSsrc, unsigned int audioSsrc,
                                     qint64 captureMs, bool isScreen)
{
    // 无时间戳 → 直接渲染
    if (captureMs == 0)
        return Render;

    // 无音频时钟 → 直接渲染
    if (!m_audioClock)
        return Render;
    qint64 audioTime = m_audioClock(audioSsrc);
    if (audioTime == 0)
        return Render;

    // 音频停滞检测：连续 N 帧时钟不前进 → 暂停同步（放行渲染）
    auto& progress = m_audioProgress[videoSsrc];
    if (audioTime == progress.lastMs) {
        if (++progress.stalledFrames >= AUDIO_STALL_FRAMES)
            return Render;
    } else {
        progress.stalledFrames = 0;
        progress.lastMs = audioTime;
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

void AVSync::resetDrops(unsigned int videoSsrc)
{
    m_audioProgress.erase(videoSsrc);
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


bool AVSync::selectFrame(quint64 track, unsigned int audioSsrc, bool isScreen, VideoFrame& frame)
{
    auto& state = m_presentations[track];
    if (state.videoSsrc != frame.ssrc) {
        resetDrops(state.videoSsrc);
        state = Presentation{};
        state.videoSsrc = frame.ssrc;
    }
    const Action action = audioSsrc ? decide(frame.ssrc, audioSsrc, frame.captureMs, isScreen) : Render;
    if (action == Enqueue) { state.held = frame; return false; }
    if (action == Drop) {
        if (state.held.pixels.y.isEmpty()) return false;
        frame = std::move(state.held);
    }
    state.held = VideoFrame{};
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(FEATURE_RTC_AV_PRESENTATION_DELAY)
    if (frame.ssrc > 0) {
        state.delay.enqueue(frame);
        if (state.delay.size() <= 2) return false;
        frame = state.delay.dequeue();
    }
#endif
    return true;
}

void AVSync::clearTrack(quint64 track)
{
    auto it = m_presentations.find(track);
    if (it == m_presentations.end()) return;
    resetDrops(it->second.videoSsrc);
    m_presentations.erase(it);
}

void AVSync::clear()
{
    while (!m_presentations.empty()) clearTrack(m_presentations.begin()->first);
    m_audioProgress.clear();
    m_consecutiveDrops.clear();
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_lastIdrRequestCaptureMs.clear();
#endif
#ifdef FEATURE_RTCP_TIMING_FIXES
    m_outOfWindowSinceMs.clear();
    m_outOfWindowDirection.clear();
    m_syncBypassed.clear();
#endif
}
