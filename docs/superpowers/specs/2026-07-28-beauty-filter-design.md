# 美颜磨皮功能设计

## 概述

在摄像头采集管线中插入美颜滤镜，提供磨皮+美白+红润效果，开关控制，本地预览和远端编码统一生效。

## 范围

- 磨皮：双边滤波保边平滑，仅皮肤区域
- 美白：Y 通道 LUT 曲线提亮
- 红润：Cr 通道微调 +6
- 控制：仅开/关，无参数调节
- 生效范围：本地预览 + 远端编码流，处理一次共用

## 性能指标

| 指标 | 目标 |
|---|---|
| 单帧耗时 | < 15ms（640×480） |
| 关闭开销 | 零开销（三元运算符旁路） |
| 颜色转换 | 开启多 1 次 YCrCb→BGR（~0.5ms），关闭不变 |
| 堆分配 | 0（缓冲区复用） |

## 架构

### 文件变更

| 操作 | 文件 | 说明 |
|---|---|---|
| 新增 | `video/beauty_filter.h` | BeautyFilter 类声明 |
| 新增 | `video/beauty_filter.cpp` | 实现，~80 行 |
| 修改 | `video/camera_capture.h` | 加 BeautyFilter 成员 + setBeautyOn()/isBeautyOn() |
| 修改 | `video/camera_capture.cpp` | slot_capture() 中一行三元接入 |
| 修改 | `meeting_dialog.h` | 加美颜开关按钮声明 |
| 修改 | `meeting_dialog.cpp` | 按钮连接，调用 cameraCapture->setBeautyOn() |
| 修改 | `WeMeetClient.pro` | 加 beauty_filter 源文件 |

### 数据流

```
CameraCapture::slot_capture()
  cv::VideoCapture::read() → cv::resize(640×480) → BGR
    │
    ├─ m_beauty.isEnabled()==true  → m_beauty.apply(bgr) → BGR(美颜后)
    └─ m_beauty.isEnabled()==false → 直接原 BGR
    │
  cv::cvtColor(BGR→RGB)  ← 统一走这一行
    │
  QImage → sig_localPreviewFrame / SimulcastEncoder
```

## BeautyFilter 类

### 接口

```cpp
class BeautyFilter {
public:
    void setEnabled(bool on)  { m_enabled = on; }
    bool isEnabled() const    { return m_enabled; }

    // 输入 BGR，输出 BGR（美颜后）。关闭时不应调用
    cv::Mat apply(const cv::Mat& bgr);

private:
    bool m_enabled = false;

    // 每帧复用的缓冲区
    cv::Mat m_ycrcb;     // BGR → 亮度+色度分离
    cv::Mat m_skinMask;  // 皮肤位置，白=皮肤 黑=非皮肤
    cv::Mat m_smooth;    // 亮度通道模糊临时结果
    cv::Mat m_lutY;      // 提亮曲线查找表，256×1
};
```

### apply() 算法流程

```
BGR(输入)
  → cv::cvtColor(BGR→YCrCb)        // 亮度+色度分离
  → 肤色检测                         // 遍历 Cr/Cb: 77≤Cb≤127 && 133≤Cr≤173 → m_skinMask
  → cv::split → planes[Y,Cr,Cb]     // 拆三个通道
  → cv::bilateralFilter(Y, m_smooth, d=5, sigmaColor=50, sigmaSpace=50)
  → cv::LUT(m_smooth, m_lutY, m_smooth)  // 查表提亮
  → m_smooth.copyTo(planes[Y], m_skinMask) // 只写回皮肤区
  → planes[Cr] += 6 (仅 skinMask 内像素)   // 红润
  → cv::merge → YCrCb
  → cv::cvtColor(YCrCb→BGR)         // 转回 BGR 输出
```

### m_lutY 初始化

```cpp
for (int i = 0; i < 256; i++)
    m_lutY.at<uchar>(i) = cv::saturate_cast<uchar>(i + 10);
```

offset=10，暗部多提、亮部饱和截断，最简单有效。

## 接入点

### camera_capture.h 改动

```cpp
#include "beauty_filter.h"

class CameraCapture : public QObject {
    // ...
public:
    void setBeautyOn(bool on) { m_beauty.setEnabled(on); }
private:
    BeautyFilter m_beauty;
};
```

### camera_capture.cpp 改动（slot_capture 中一行）

```cpp
// 原代码:
// cv::cvtColor(scaled, rgbFrame, cv::COLOR_BGR2RGB);

// 改为:
cv::Mat src = m_beauty.isEnabled() ? m_beauty.apply(scaled) : scaled;
cv::cvtColor(src, rgbFrame, cv::COLOR_BGR2RGB);
```

### UI 控制

MeetingDialog 加一个美颜按钮，点击切换开关状态，直接调 `CameraCapture::setBeautyOn()`。

## 测试

- 开启美颜 → 本地预览显示美颜效果
- 关闭美颜 → 恢复原始画面
- 双客户端 → B 端看到 A 端美颜后画面
- 性能：开启后帧率不下降（25fps 维持）
- 边界：低光环境肤色检测不误判

## 不在范围内

- 大眼、瘦脸等面部形变
- 强度滑块调节
- GPU shader 加速
