#ifndef VIDEO_COMMON_H
#define VIDEO_COMMON_H

#include "opencv2/core.hpp"
#include "opencv2/imgproc.hpp"
#include "opencv2/highgui.hpp"
#include "opencv2/imgproc/types_c.h"

#define FRAME_RATE (15)  // 与 h264_encoder time_base={1,15} 对齐（摄像头）
#define SCREEN_FRAME_RATE (8)  // 屏幕共享帧率
#define SCREEN_WIDTH (960)   // 960×540：平衡清晰度与延迟，端到端 ~200ms
#define SCREEN_HEIGHT (540)

// 码率配置（bps）
#define CAMERA_BITRATE  (2000000)   // 相机 2Mbps（640×480 @15fps）
#define SCREEN_BITRATE  (2000000)   // 屏幕 2Mbps（960×540 @8fps，I 帧 ~60KB）

#endif // VIDEO_COMMON_H
