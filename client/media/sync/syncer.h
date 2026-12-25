#ifndef SYNCER_H
#define SYNCER_H

#include <functional>
#include <map>
#include <QtGlobal>

// 摄像头音画同步器：以远端音频播放时钟为基准，判断当前摄像头帧是否应渲染
class Syncer {
public:
    static constexpr int SYNC_WINDOW_MS       = 200;   // 允许的音画误差窗口（±200ms）
    static constexpr int MAX_SKIP_COUNT       = 12;    // 连续跳过满 12 帧(≈0.5s) → 开启直通渲染防冻屏
    static constexpr int KEYFRAME_DROP_LIMIT  = 3;     // 连续落后丢满 3 帧 → 请求关键帧
    static constexpr int KEYFRAME_COOLDOWN_MS = 2000;  // 请求关键帧的冷却间隔（2 秒）

    void setAudioClock(std::function<qint64(int userId)> clock) { m_audioClock = std::move(clock); }
    void setKeyFrameCallback(std::function<void(int userId)> callback) {
        m_keyFrameCallback = std::move(callback);
    }

    bool shouldRender(int userId, unsigned int videoSsrc, qint64 captureMs);
    void removeStream(int userId);
    void clear();

private:
    struct StreamState {
        unsigned int videoSsrc      = 0;      // 当前视频 SSRC（高低清切流时用于重置状态）
        int          dropCount      = 0;      // 连续落后丢帧次数
        qint64       lastKeyFrameMs = 0;      // 上次请求关键帧时的采集时刻（冷却防刷屏）
        int          skipCount      = 0;      // 连续跳过未上屏帧数（防冻屏计数）
        bool         directRender   = false;  // 直通渲染开关（防冻屏触发后直接画，重新对齐后自动关闭）
    };

    std::function<qint64(int)>  m_audioClock;
    std::function<void(int)>    m_keyFrameCallback;
    std::map<int, StreamState>  m_streams;
};

#endif // SYNCER_H
