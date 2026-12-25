#include "net/quality_control.h"
#include <cstdio>

void QualityControl::onReport(unsigned int ssrc, StreamType type, VideoQuality quality,
                              uint32_t maxSeq, float loss, float jitterMs,
                              uint64_t nowMs)
{
    // 1. 只处理当前正在转发给该用户的视频档位
    if (type == STREAM_AUDIO) return;
    if (!allowVideo(type, quality)) return;

    // 2. 序号没涨说明期间没收到新包，忽略旧报告
    auto it = m_lastSeq.find(ssrc);
    if (it != m_lastSeq.end() && it->second == maxSeq) return;
    m_lastSeq[ssrc] = maxSeq;
    m_lastReportMs = nowMs;

    // 3. 按当前画质档位决定升降级
    QualityState& state = (type == STREAM_SCREEN) ? m_screen : m_camera;

    if (state.level == QUALITY_HIGH) {
        // 当前高清：连续 2 次网络差 → 降到标清
        if (loss > 0.08f || jitterMs > 50.0f) {
            if (++state.streak >= 2) {
                state = {QUALITY_LOW, 0};
                printf("[QualityControl] LAYER_DOWN type=%d quality=%d loss=%.3f jitter=%.1f\n",
                       type, state.level, loss, jitterMs);
            }
        } else {
            state.streak = 0;
        }
    } else {
        // 当前标清：连续 5 次网络好 → 升回高清
        if (loss < 0.02f && jitterMs < 20.0f) {
            if (++state.streak >= 5) {
                state = {QUALITY_HIGH, 0};
                printf("[QualityControl] LAYER_UP type=%d quality=%d loss=%.3f jitter=%.1f\n",
                       type, state.level, loss, jitterMs);
            }
        } else {
            state.streak = 0;
        }
    }
}

bool QualityControl::allowVideo(StreamType type, VideoQuality quality) const
{
    const VideoQuality target = (type == STREAM_SCREEN) ? m_screen.level : m_camera.level;
    return quality == target;
}

void QualityControl::checkTimeout(uint64_t nowMs)
{
    if (m_lastReportMs == 0) return;  // 刚进会还没发过第一份报告，不误降级
    if (nowMs <= m_lastReportMs || nowMs - m_lastReportMs <= 10000) return;

    if (m_camera.level > QUALITY_LOW || m_screen.level > QUALITY_LOW) {
        m_camera = {QUALITY_LOW, 0};
        m_screen = {QUALITY_LOW, 0};
        printf("[QualityControl] LAYER_TIMEOUT -> quality=%d\n", QUALITY_LOW);
    }
}

void QualityControl::forgetSsrc(unsigned int ssrc)
{
    m_lastSeq.erase(ssrc);
}
