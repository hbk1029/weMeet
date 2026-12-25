#pragma once

#include "common/protocol.h"
#include <cstdint>
#include <map>

// 画质档位（当前双层：标清/高清；后续扩三层可顺延 QUALITY_ULTRA = 2）
enum VideoQuality {
    QUALITY_LOW  = 0,  // 标清
    QUALITY_HIGH = 1,  // 高清
};

// 单个接收者的视频画质调节器（挂在 UDPServer::Member 内，生命周期与成员绑定）
class QualityControl {
public:
    // 收到客户端 RTCP 质量报告，决定是否升降当前画质档位
    void onReport(unsigned int ssrc, StreamType type, VideoQuality quality,
                  uint32_t maxSeq, float loss, float jitterMs, uint64_t nowMs);

    // 转发前判断：这条视频流（摄像头/屏幕 + 标清/高清）是否匹配该接收者当前选中的档位
    bool allowVideo(StreamType type, VideoQuality quality) const;

    // 定时检查：超过 10 秒未收到该接收者的 RTCP 报告则自动降到标清
    void checkTimeout(uint64_t nowMs);

    // 远端成员离会时，清理其流的旧包序号记录
    void forgetSsrc(unsigned int ssrc);

private:
    struct QualityState {
        VideoQuality level = QUALITY_HIGH;  // 当前档位（默认高清）
        int streak = 0;                     // 连续差/好报告次数（防画面闪烁）
    };

    QualityState m_camera;  // 摄像头画质状态
    QualityState m_screen;  // 屏幕共享画质状态
    uint64_t m_lastReportMs = 0;
    std::map<unsigned int, uint32_t> m_lastSeq;  // 每条远端流上次最大序号（过滤旧报告）
};
