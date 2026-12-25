#include "syncer.h"

bool Syncer::shouldRender(int userId, unsigned int videoSsrc, qint64 captureMs)
{
    StreamState& state = m_streams[userId];

    // 高低清切流（SSRC 变化）→ 重置这路同步状态
    if (state.videoSsrc != videoSsrc) {
        state = StreamState{};
        state.videoSsrc = videoSsrc;
    }

    // 1. 没有活声音可对齐（未开麦 / 停说超 100ms）→ 直接渲染
    if (userId <= 0 || captureMs == 0 || !m_audioClock) return true;
    const qint64 playbackMs = m_audioClock(userId);
    if (playbackMs == 0) return true;

    // 2. 算时间差：正数 = 画面快了，负数 = 画面慢了
    const qint64 diff = captureMs - playbackMs;

    // 3. 在允许窗口内 → 已对齐，清零计数并关闭直通渲染，正常渲染
    if (diff >= -SYNC_WINDOW_MS && diff <= SYNC_WINDOW_MS) {
        state.skipCount    = 0;
        state.dropCount    = 0;
        state.directRender = false;
        return true;
    }

    // 4. 已开启直通渲染 → 不再拦帧，直到重新对齐（第 3 步）
    if (state.directRender) return true;

    // 5. 准备跳过本帧：连续跳过满 12 帧(≈0.5s)仍未对齐 → 开启直通渲染防冻屏
    if (++state.skipCount >= MAX_SKIP_COUNT) {
        state.directRender = true;
        state.dropCount    = 0;
        return true;
    }

    // 6. 画面超前 → 跳过等待；画面落后 → 丢弃（连丢 3 帧且满 2 秒冷却，请求关键帧）
    if (diff > SYNC_WINDOW_MS) return false;

    if (++state.dropCount >= KEYFRAME_DROP_LIMIT && m_keyFrameCallback) {
        if (state.lastKeyFrameMs <= 0 || captureMs - state.lastKeyFrameMs >= KEYFRAME_COOLDOWN_MS) {
            m_keyFrameCallback(userId);
            state.lastKeyFrameMs = captureMs;
        }
        state.dropCount = 0;
    }
    return false;
}

void Syncer::removeStream(int userId)
{
    m_streams.erase(userId);
}

void Syncer::clear()
{
    m_streams.clear();
}
