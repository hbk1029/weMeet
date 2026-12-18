#ifndef AV_SYNC_H
#define AV_SYNC_H

#include <functional>
#include <map>
#include <QtGlobal>
#include <QQueue>
#include "video/video_frame.h"
class RtcpManager;

class AVSync {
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

    void setAudioClock(std::function<qint64(unsigned int)> clock)        { m_audioClock = clock; }
    void setBufferTime(std::function<qint64()> getBufMs)    { m_getBufMs = getBufMs; }
    void setRtcpManager(RtcpManager* rtcp)                   { m_pRtcp = rtcp; }
    void setIdrCallback(std::function<void(unsigned int ssrc, bool isScreen)> cb) { m_idrCb = cb; }

    Action decide(unsigned int videoSsrc, unsigned int audioSsrc,
                  qint64 captureMs, bool isScreen);
    void resetDrops(unsigned int videoSsrc);
    // One presentation state per logical camera/screen, independent of UI widgets.
    bool selectFrame(quint64 track, unsigned int audioSsrc, bool isScreen, VideoFrame& frame);
    void clearTrack(quint64 track);
    void clear();

private:
    std::function<qint64(unsigned int)> m_audioClock;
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
    struct AudioProgress { qint64 lastMs = 0; int stalledFrames = 0; };
    std::map<unsigned int, AudioProgress> m_audioProgress;
    struct Presentation {
        unsigned int videoSsrc = 0;
        VideoFrame held;
        QQueue<VideoFrame> delay;
    };
    std::map<quint64, Presentation> m_presentations;
};


#endif // AV_SYNC_H
