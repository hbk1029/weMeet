#ifndef VIDEO_COMMON_H
#define VIDEO_COMMON_H

#include "opencv2/core.hpp"
#include "opencv2/imgproc.hpp"
#include "opencv2/highgui.hpp"
#include "opencv2/imgproc/types_c.h"

#define FRAME_RATE (15)  // 与 h264_encoder time_base={1,15} 对齐
#define SCREEN_WIDTH (960)   // 屏幕共享采集宽度
#define SCREEN_HEIGHT (540)  // 屏幕共享采集高度

// 码率配置（bps）：相机和屏幕共享分别设置，避免屏幕内容码率不足导致模糊
#define CAMERA_BITRATE  (2000000)  // 相机 2Mbps（640×480 @15fps，提升清晰度）
#define SCREEN_BITRATE  (3000000)  // 屏幕 3Mbps（960×540 @15fps，文字清晰度要求高）

#endif // VIDEO_COMMON_H
