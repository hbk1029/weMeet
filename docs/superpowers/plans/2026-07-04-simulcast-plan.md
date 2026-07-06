# Simulcast 多层视频编码 + SFU 选层转发 实施计划

> **教学模式**：此计划遵循 CLAUDE.md 8.4 节——每步先讲解实现逻辑、思路、注意事项，用户自己写代码，Claude 负责检查。

**目标**：摄像头和屏幕共享各产生 2 层 H.264 码流，SFU 基于 RTCP RR 丢包率/抖动为每个接收端独立选层转发。

**架构**：新建 SimulcastEncoder 包装 N 个 VideoEncoder，协议扩至每源 2 SSRC，UDPServer 新增 ReceiverState + 选层算法。

**技术栈**：C++17, Qt 5.15.2 MinGW 32bit, FFmpeg H.264, 自研 RTP/RTCP

---

## 前置说明

### 当前代码现状

| 模块 | 现状 |
|------|------|
| CameraCapture | 只采集原始帧 `sig_newFrame(QImage)`，**没有连接编码器**，摄像头帧当前不发送 |
| ScreenCapture | 拥有 `VideoEncoder*`，但创建代码被 `#if 0` 禁用 |
| VideoEncoder | `init(w,h,fps,bitrate)` 单分辨率，无独立 Worker 线程 |
| Kernel | 单 `m_ssrcCamera` + 单 `m_cameraSeq` |
| 协议 | JOIN/CREATE/MEMBER_INFO 只有单 `ssrcCamera` |
| UDPServer | SSRC 路由表转发，与流数量无关 |
| MemberUdpInfo | 每用户单 `ssrcCamera` |

---

### Task 1: SimulcastConfig 结构体 + SimulcastEncoder 头文件

**文件**：新建 `video/simulcast_encoder.h`

**实现逻辑**：
SimulcastEncoder 是 VideoEncoder 的管理器，内部持有 N 个 VideoEncoder 实例。对上游（CameraCapture/ScreenCapture）暴露与单个 VideoEncoder 相同的接口，对下游（Kernel RTP 发送）通过信号的 `layer` 参数区分层。

**实现思路**：
1. 定义 `SimulcastConfig` 结构体，包含层数 `layerCount` 和每层参数 `{width, height, fps, bitrate}`
2. `SimulcastEncoder` 继承 `QObject(nullptr)`——没有 parent，因为内部编码器需要独立线程
3. 用 `vector<unique_ptr<VideoEncoder>>` 管理编码器数组
4. 每个 VideoEncoder 移到独立的 `QThread`（因为 VideoEncoder 当前没有自己的线程，我们在 SimulcastEncoder 里创建线程管理）

**注意事项**：
- 构造函数不做事，`init(const SimulcastConfig&)` 才分配资源——对齐 WeMeetClient 项目 `init/destroy` 模式
- 信号 `sig_encodedData(QByteArray data, int layer, qint64 captureMs)`：layer=0 低层，layer=1 高层
- `slot_requestKeyFrame()` 必须用 `QMetaObject::invokeMethod` 同时触发所有层的 IDR（保证层切换时参考帧对齐）
- TCP 降级时（`slot_setTcpFallback(bool)`）只发高层，跳过低层编码

**代码写法引导**：
```cpp
// video/simulcast_encoder.h

#ifndef SIMULCAST_ENCODER_H
#define SIMULCAST_ENCODER_H

#include <QObject>
#include <QImage>
#include <vector>
#include <memory>
#include <atomic>
using namespace std;

struct SimulcastConfig {
    int layerCount = 2;  // 预留扩展3层
    struct Layer {
        int width;
        int height;
        int fps;
        int bitrate;
    };
    Layer layers[3];
};

class VideoEncoder;

class SimulcastEncoder : public QObject
{
    Q_OBJECT
public:
    explicit SimulcastEncoder(QObject* parent = nullptr);
    ~SimulcastEncoder();

    bool init(const SimulcastConfig& cfg);
    void destroy();
    void start();
    void stop();

    // 逐层设置码率（RTCP AIMD 调用）
    void setLayerBitrate(int layer, int bitrate);

signals:
    // layer: 0=低层, 1=高层; captureMs: 采集时间戳
    void sig_encodedData(QByteArray data, int layer, qint64 captureMs);

public slots:
    void slot_encodeFrame(QImage img);
    void slot_encodeFrameWithMs(QImage img, qint64 captureMs);
    void slot_requestKeyFrame();
    void slot_setTcpFallback(bool enabled);

private:
    SimulcastConfig m_config;
    vector<unique_ptr<VideoEncoder>> m_encoders;  // [0]=低层, [1]=高层
    vector<unique_ptr<QThread>> m_threads;        // 每层独立线程
    atomic<bool> m_tcpFallback{false};            // TCP 降级标记
    atomic<bool> m_started{false};
};

#endif // SIMULCAST_ENCODER_H
```

**检查点**：头文件写完后告诉我，我来检查。

---

### Task 2: SimulcastEncoder 实现

**文件**：新建 `video/simulcast_encoder.cpp`

**实现逻辑**：

**init()** — 按 `SimulcastConfig::layerCount` 创建对应数量的 VideoEncoder + QThread：
1. 遍历 `m_config.layers[0..layerCount-1]`
2. 每个层创建 `VideoEncoder(nullptr)` + `QThread`
3. `VideoEncoder::init(width, height, fps, bitrate)`
4. 编码器移到对应线程，`thread->start()`

**destroy()** — 逆操作：
1. `stop()` 先停
2. 每个线程 `quit() → wait(3000)`
3. 释放编码器和线程

**start()/stop()** — 设置 `m_started` 标记位

**slot_encodeFrame(QImage)** — 核心分发逻辑：
1. 如果 `m_tcpFallback` 为 true：只向高层编码器 `invokeMethod("slot_encode", img)`，跳过低层
2. 否则：高层直送原图，低层先 `img.scaled(lowWidth, lowHeight, Qt::IgnoreAspectRatio, Qt::FastTransformation)` 再送
3. 两路都通过 `QMetaObject::invokeMethod` 跨线程投递

**slot_requestKeyFrame()** — 遍历所有编码器：
1. `QMetaObject::invokeMethod(encoder, "slot_requestKeyFrame")` 跨线程调用

**setLayerBitrate()** — 设置某层码率：
1. `QMetaObject::invokeMethod(m_encoders[layer], "slot_setBitrate", Q_ARG(int, bitrate))`

**与下游信号的连接**（在 init 里做）：
1. 连接每个 VideoEncoder::sig_encodedData 到一个 lambda
2. lambda 知道自己对应哪一层，emit `SimulcastEncoder::sig_encodedData(data, layer, captureMs)`

**注意事项**：
- VideoEncoder 当前 `sig_encodedData(QByteArray data)` 不带 captureMs。SimulcastEncoder 需要记录每帧的 captureMs，在编码完成回调时传出
- 可以用成员变量 `atomic<qint64> m_currentCaptureMs`，slot_encodeFrame 时写入，编码完成时读出
- 如果不要求精确 captureMs（与 lip-sync 相关），可以先填 0

**检查点**：实现文件写完后告诉我，我来检查。

---

### Task 3: VideoEncoder 信号加 layer 参数

**文件**：修改 `video/video_encoder.h`、`video/video_encoder.cpp`

**实现逻辑**：
VideoEncoder 的信号 `sig_encodedData(QByteArray)` 当前不带层信息。SimulcastEncoder 需要知道完成的是哪一层的编码。两种方案：

**方案 A（推荐）**：不改 VideoEncoder，在 SimulcastEncoder 的 init 里用 lambda 包一层——connect 每个编码器时 lambda 知道自己是第几层。对 VideoEncoder 零侵入。

**方案 B**：给 VideoEncoder 加 `m_layer` 成员和 `setLayer(int)`，信号里带 layer。

**本项目选择方案 A**——不改 VideoEncoder，保持它简单。SimulcastEncoder 的 init() 里做：

```cpp
for (int i = 0; i < cfg.layerCount; i++) {
    auto* encoder = m_encoders[i].get();
    int layer = i;

    connect(encoder, &VideoEncoder::sig_encodedData, this,
        [this, layer](QByteArray data) {
            if (!m_started) return;
            qint64 captureMs = m_currentCaptureMs.load();
            Q_EMIT sig_encodedData(data, layer, captureMs);
        }, Qt::QueuedConnection);
}
```

**注意事项**：
- 跨线程 connect 必须是 `Qt::QueuedConnection`（编码器在工作线程，SimulcastEncoder 在主线程）
- `m_currentCaptureMs` 是 `atomic<qint64>`，slot_encodeFrame 写入，编码完成回调读出

**检查点**：确认 SimulcastEncoder 中 connect 的写法正确即可，VideoEncoder 本身不需要改。告诉我你的实现思路。

---

### Task 4: CameraCapture 集成 SimulcastEncoder

**文件**：修改 `video/camera_capture.h`、`video/camera_capture.cpp`

**实现逻辑**：
当前 CameraCapture 只有采集功能，没有编码器。需要新增：
1. 创建并持有 `SimulcastEncoder*`
2. 采集到帧后，除了 emit `sig_newFrame` 做本地预览，还要把帧送入 SimulcastEncoder
3. 暴露 SimulcastEncoder 的指针给 MeetingDialog（用于连接 RTP 发送）

**实现思路**：
1. CameraCapture.h 新增成员 `unique_ptr<SimulcastEncoder> m_pEncoder`
2. 构造函数或 init 中创建 `m_pEncoder = make_unique<SimulcastEncoder>(nullptr)`
3. `slot_capture()` 中，`emit sig_newFrame(img)` 之后加一行：`m_pEncoder->slot_encodeFrame(img)`
4. 新增 `encoder()` getter 方法返回 `m_pEncoder.get()`
5. stop/destroy 中清理编码器

**注意事项**：
- CameraCapture 的 init() 只是启动摄像头采集，SimulcastEncoder 的 init(SimulcastConfig) 谁调？
  - 建议由 MeetingDialog 在 `initCameraPipe()` 中调用：
    1. 创建 CameraCapture
    2. 创建 SimulcastEncoder → init(config)
    3. 把 SimulcastEncoder 注入 CameraCapture（或反过来 CameraCapture 持有编码器）
  - 对齐项目现有模式：ScreenCapture 持有 VideoEncoder，所以 CameraCapture 也持有 SimulcastEncoder
- `sig_newFrame` 保留不变（本地预览用），编码走 SimulcastEncoder 内部路径
- captureMs 需要在 slot_capture 中从 `m_pCaptureMs` 读取，传入 `slot_encodeFrameWithMs`

**代码写法引导**：

camera_capture.h 新增：
```cpp
#include "simulcast_encoder.h"
// ...
unique_ptr<SimulcastEncoder> m_pEncoder;

public:
    SimulcastEncoder* encoder() const { return m_pEncoder.get(); }
```

camera_capture.cpp slot_capture 新增编码调用：
```cpp
void CameraCapture::slot_capture() {
    // ... 现有采集逻辑 ...
    QImage img(rgbData, w, h, QImage::Format_RGB888);
    QImage copy = img.copy(); // 给本地预览
    
    qint64 captureMs = m_pCaptureMs ? m_pCaptureMs->load() : 0;
    
    Q_EMIT sig_newFrame(copy);  // 保留：本地预览
    
    if (m_pEncoder) {
        m_pEncoder->slot_encodeFrameWithMs(img, captureMs);
    }
}
```

**检查点**：头文件和实现改完后告诉我。

---

### Task 5: ScreenCapture 集成 SimulcastEncoder

**文件**：修改 `video/screen_capture.h`、`video/screen_capture.cpp`

**实现逻辑**：
ScreenCapture 当前持有 `unique_ptr<VideoEncoder> m_pVideoEncoder`（创建代码 #if 0 禁用）。需要改为持有 `SimulcastEncoder`。

**实现思路**：
1. 把 `unique_ptr<VideoEncoder>` 替换为 `unique_ptr<SimulcastEncoder>`
2. 在 start 或 MeetingDialog 的 init 中调用 `SimulcastEncoder::init(screenConfig)`
3. `sig_encodeFrame` 信号的接收端（lambda 或 slot）原来调 `m_pVideoEncoder->slot_encode()`，改为调 `m_pSimulcastEncoder->slot_encodeFrame()`
4. 信号转发：原来 `connect(m_pVideoEncoder, sig_encodedData, this, sig_videoFrame)`，改为 `connect(m_pSimulcastEncoder, sig_encodedData, ...)`。注意新信号多了 layer 参数

**注意事项**：
- 当前 `sig_videoFrame(QByteArray data)` 不带 layer 参数，需要扩展或新增信号
- 建议新增 `sig_videoFrame(QByteArray data, int layer, qint64 captureMs)`，旧信号删除（全项目搜索引用替换）
- ScreenCapture 的编码器工作线程 `m_pWorkerThread` 可以保留——SimulcastEncoder 内部已经管理每层的线程，ScreenCapture 不再需要直接管理编码线程
- 简化：删除 `m_pWorkerThread`，SimulcastEncoder 内部管线程

**检查点**：改完后告诉我。

---

### Task 6: 协议扩展

**文件**：修改 `network/def.h`（客户端）、`WeMeetServer/Net/def.h`（服务端）

**实现逻辑**：
所有携带 SSRC 的协议结构体中，把单 `ssrcCamera` 扩展为 `ssrcCameraLow + ssrcCameraHigh`，`ssrcScreen` 同理。

**需要改的结构体**（客户端 + 服务端）：

| 结构体 | 改动 |
|--------|------|
| `_STRU_MEETING_CREATE_RQ` | `ssrcCamera` → `ssrcCameraLow + ssrcCameraHigh`；`ssrcScreen` → `ssrcScreenLow + ssrcScreenHigh` |
| `_STRU_MEETING_JOIN_RQ` | 同上 |
| `_STRU_MEETING_JOIN_NOTIFY` | 同上 |
| `_STRU_MEETING_MEMBER_INFO` | 同上 |

**注意事项**：
- 字段顺序保持——`ssrcAudio` 之后是 `ssrcCameraLow/ssrcCameraHigh`，再是 `ssrcScreenLow/ssrcScreenHigh`
- 协议号不变（CREATE_RQ=1011, JOIN_RQ=1012 等），只是字段扩展
- **客户端和服务端必须同步改动**，否则 struct 大小不匹配会解析错乱
- `_STRU_MEETING_VIDEO_RQ`（视频数据包）**不改**——视频数据包里没有 SSRC 字段，SSRC 是 RTP 头管的

**检查点**：两端 def.h 改完后告诉我。

---

### Task 7: Kernel SSRC 生成和注册适配

**文件**：修改 `kernel.h`、`kernel.cpp`

**实现逻辑**：
当前 Kernel 只有单 `m_ssrcCamera` + 单 `m_cameraSeq`。Simulcast 需要每个层独立的 SSRC 和序列号。

**实现思路**：

1. **成员变量扩展**（kernel.h）：
```cpp
// 旧（删除）
unsigned int m_ssrcCamera;
unsigned short m_cameraSeq;
unsigned int m_ssrcScreen;
unsigned short m_screenSeq;

// 新
unsigned int m_ssrcCameraLow, m_ssrcCameraHigh;
unsigned short m_cameraSeqLow, m_cameraSeqHigh;
unsigned int m_ssrcScreenLow, m_ssrcScreenHigh;
unsigned short m_screenSeqLow, m_screenSeqHigh;
```

2. **SSRC 生成规则**（kernel.cpp init 阶段）：
```cpp
// 音频 SSRC 是基址，+1/+2 给 Camera Low/High，+3/+4 给 Screen Low/High
m_ssrcAudio = generateSsrc();       // 偶数
m_ssrcCameraLow  = m_ssrcAudio + 1;
m_ssrcCameraHigh = m_ssrcAudio + 2;
m_ssrcScreenLow  = m_ssrcAudio + 3;
m_ssrcScreenHigh = m_ssrcAudio + 4;
```
因为 `generateSsrc()` 返回 30 位随机数，+4 不溢出。

3. **RTP 发送路由**（`slot_meetingVideo`）：
当前 `slot_meetingVideo(QByteArray data, int videoSource)` 不区分层。需要新增 layer 参数。

SimulcastEncoder 的 `sig_encodedData(data, layer, captureMs)` → MeetingDialog 转发到 Kernel → Kernel 根据 `(videoSource, layer)` 选择对应 SSRC 和序列号。

4. **registerRemoteSsrc 扩参**（kernel.h + kernel.cpp）：
```cpp
// 旧签名
void registerRemoteSsrc(unsigned int ssrcAudio, unsigned int ssrcCamera,
                         unsigned int ssrcScreen, unsigned int userId,
                         const QString& userName);

// 新签名
void registerRemoteSsrc(unsigned int ssrcAudio,
                         unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                         unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh,
                         unsigned int userId, const QString& userName);
```

内部实现：
- `m_ssrcToUserId` 注册所有 5 个 SSRC
- 摄像头 Low/High 各自创建独立的 VideoDecoder + OpenGLRenderer
- 每个解码器通过 `getOrCreateDecoder(userId, userName)` 创建，按 layer 区分

**注意事项**：
- 远端 SSRC 注册时，`ssrcCameraHigh` 可能为 0（发送端不支持 simulcast）。需要加 `if (ssrcCameraHigh)` 守卫
- `m_remoteScreenSsrc` 当前是单值 member，需要改为 `map<userId, pair<low, high>>` 或类似结构
- 协议解析处（`dealMeetingJoinNotify` 等）读取新字段

**检查点**：改完后告诉我。

---

### Task 8: MeetingDialog 编码器创建和信号路由适配

**文件**：修改 `meeting_dialog.h`、`meeting_dialog.cpp`

**实现逻辑**：
MeetingDialog 负责创建 CameraCapture/ScreenCapture，并配置它们的 SimulcastEncoder，然后连接编码器信号到 Kernel 的 RTP 发送。

**实现思路**：

1. **initCameraPipe() 改造**：
```cpp
void MeetingDialog::initCameraPipe() {
    // CameraCapture + SimulcastEncoder
    m_pCameraCapture = make_unique<CameraCapture>(nullptr);

    SimulcastConfig camCfg;
    camCfg.layerCount = 2;
    camCfg.layers[0] = {320, 240, 15, 300000};   // 低层
    camCfg.layers[1] = {640, 480, 15, 2000000};  // 高层
    auto* camEncoder = new SimulcastEncoder(nullptr);
    camEncoder->init(camCfg);
    m_pCameraCapture->setEncoder(camEncoder);  // 需要新增 setter

    // 连接编码器输出到 Kernel RTP 发送
    connect(camEncoder, &SimulcastEncoder::sig_encodedData, this,
        [this](QByteArray data, int layer, qint64 captureMs) {
            Q_EMIT sig_videoFrame(data, STREAM_CAMERA, layer, captureMs);
        });

    // ScreenCapture 同理
    m_pScreenCapture = make_unique<ScreenCapture>(nullptr);
    SimulcastConfig screenCfg;
    screenCfg.layerCount = 2;
    screenCfg.layers[0] = {480, 270, 8, 400000};
    screenCfg.layers[1] = {960, 540, 8, 2000000};
    auto* screenEncoder = new SimulcastEncoder(nullptr);
    screenEncoder->init(screenCfg);
    m_pScreenCapture->setEncoder(screenEncoder);

    connect(screenEncoder, &SimulcastEncoder::sig_encodedData, this,
        [this](QByteArray data, int layer, qint64 captureMs) {
            Q_EMIT sig_videoFrame(data, STREAM_SCREEN, layer, captureMs);
        });
}
```

2. **sig_videoFrame 信号扩展**：
```cpp
// meeting_dialog.h
signals:
    void sig_videoFrame(QByteArray data, int videoSource, int layer, qint64 captureMs);
```

3. **TCP 降级通知**：
TCP 不可用时，调用 `camEncoder->slot_setTcpFallback(true)` 和 `screenEncoder->slot_setTcpFallback(true)`

**注意事项**：
- `initCameraPipe` 中摄像头卡片的创建逻辑（getOrCreateDecoder 等）不变
- pip 本地预览的 `sig_localPreviewFrame` 不变
- 需要给 CameraCapture 和 ScreenCapture 加 `setEncoder()` 方法

**检查点**：改完后告诉我。

---

### Task 9: 服务端 MemberUdpInfo + SSRC 注册

**文件**：修改 `WeMeetServer/Kernel/kernel.h`、`WeMeetServer/Kernel/kernel.cpp`

**实现逻辑**：
服务端需要存储每个成员的 simulcast SSRC，并在 JOIN_NOTIFY/MEMBER_INFO 中广播给其他成员。

**实现思路**：

1. **MemberUdpInfo 扩展**（kernel.h）：
```cpp
struct MemberUdpInfo {
    unsigned short udpPort;
    unsigned int ssrcAudio;
    unsigned int ssrcCameraLow;
    unsigned int ssrcCameraHigh;
    unsigned int ssrcScreenLow;
    unsigned int ssrcScreenHigh;
};
```

2. **registerSsrc 扩展**：
```cpp
void Kernel::registerSsrc(unsigned int ssrcAudio,
                           unsigned int ssrcCameraLow, unsigned int ssrcCameraHigh,
                           unsigned int ssrcScreenLow, unsigned int ssrcScreenHigh,
                           int userId, int meetingId) {
    // 存储到 m_mapMemberUdp
    MemberUdpInfo info;
    info.ssrcAudio = ssrcAudio;
    info.ssrcCameraLow = ssrcCameraLow;
    info.ssrcCameraHigh = ssrcCameraHigh;
    info.ssrcScreenLow = ssrcScreenLow;
    info.ssrcScreenHigh = ssrcScreenHigh;
    m_mapMemberUdp[meetingId][userId] = info;

    // 注册到 UDPServer 路由表
    m_pUdpServer->addSsrc({ssrcAudio, userId, meetingId, 0, addr});
    m_pUdpServer->addSsrc({ssrcCameraLow, userId, meetingId, 1, addr});   // streamType=1 低层
    m_pUdpServer->addSsrc({ssrcCameraHigh, userId, meetingId, 3, addr});  // streamType=3 高层
    m_pUdpServer->addSsrc({ssrcScreenLow, userId, meetingId, 2, addr});
    m_pUdpServer->addSsrc({ssrcScreenHigh, userId, meetingId, 4, addr});
}
```

3. **dealMeetingCreateRq / dealMeetingJoinRq** — 读取新协议字段，调用新的 registerSsrc

4. **MEMBER_INFO 填充** — broadcast 时包含低高层 SSRC

**注意事项**：
- `streamType` 用于标记 simulcast 层：0=Audio, 1=CameraLow, 2=ScreenLow, 3=CameraHigh, 4=ScreenHigh
- SFU 选层时通过 streamType 判断是否为同源的高层（可以丢弃）
- `removeUserFromMeeting` 需要清理所有 5 个 SSRC

**检查点**：改完后告诉我。

---

### Task 10: SFU 选层算法（UDPServer）

**文件**：修改 `WeMeetServer/Net/udp_server.h`、`WeMeetServer/Net/udp_server.cpp`

**实现逻辑**：
UDPServer 新增每个接收端的带宽状态跟踪 + 选层决策，在转发视频包时根据目标端的当前层决定是否转发。

**实现思路**：

1. **新增数据结构**（udp_server.h）：
```cpp
struct ReceiverState {
    float lossRate = 0.0f;
    float jitterMs = 0.0f;
    int   currentLayer = 1;    // 当前选中层，0=低层, 1=高层
    int   highLossCount = 0;   // 连续高丢包次数
    int   lowLossCount = 0;    // 连续低丢包次数
    uint64_t lastUpdateMs = 0;
};

// 新增成员
map<uint64_t, map<uint64_t, ReceiverState>> m_receiverStates;
// meetingId -> (userId -> ReceiverState)
```

2. **RTCP 解析**（udp_server.cpp recvThread）：
当前 RTCP 包只做 SSRC 偏移修正 + 转发。新增：解析 RTCP RR 包内容，提取 fractionLost 和 jitter。

RTCP RR 包结构（RFC 3550）：
```
offset 0-3:   header (V=2, P, RC, PT=201, length)
offset 4-7:   reporter SSRC
offset 8-11:  report block: SSRC_1
offset 12:    fraction lost (8-bit)
offset 13-15: cumulative packets lost (24-bit)
offset 16-19: extended highest seq number
offset 20-23: interarrival jitter
offset 24-27: LSR
offset 28-31: DLSR
```

解析逻辑：
```cpp
if (isRtcp && pt == 201) {  // RR
    unsigned int reporterSsrc = readBE32(buf + 4);
    // 找到 reporter 对应的 userId 和 meetingId
    // 遍历 report blocks（可能有多个）
    int rc = buf[0] & 0x1F;  // reception report count
    for (int i = 0; i < rc; i++) {
        int offset = 8 + i * 24;
        float fracLost = (unsigned char)buf[offset + 12] / 256.0f;
        float jitter = readBE32(buf + offset + 20);
        updateReceiverState(meetingId, userId, fracLost, jitter);
    }
}
```

3. **选层算法**（新增方法）：
```cpp
void UDPServer::updateReceiverState(int meetingId, int userId,
                                     float lossRate, float jitterMs) {
    auto& st = m_receiverStates[meetingId][userId];
    st.lossRate = lossRate;
    st.jitterMs = jitterMs;
    st.lastUpdateMs = getCurrentTimeMs();

    // 降层条件（任一满足）：丢包率 > 8% 连续 2 次，或抖动 > 50ms
    if (lossRate > 0.08f || jitterMs > 50.0f) {
        st.highLossCount++;
        st.lowLossCount = 0;
        if (st.highLossCount >= 2 && st.currentLayer > 0) {
            st.currentLayer--;
            st.highLossCount = 0;
        }
    }
    // 升层条件（全部满足）：丢包率 < 2% 连续 5 次，且抖动 < 20ms
    else if (lossRate < 0.02f && jitterMs < 20.0f) {
        st.lowLossCount++;
        st.highLossCount = 0;
        if (st.lowLossCount >= 5 && st.currentLayer < 1) {
            st.currentLayer++;
            st.lowLossCount = 0;
        }
    }
    else {
        st.highLossCount = 0;
        st.lowLossCount = 0;
    }
}
```

4. **转发过滤**（recvThread 中 sendto 循环）：
```cpp
// 获取当前包的层信息
int packetLayer = getPacketLayer(ssrc, streamType);
// streamType: 1=CameraLow, 3=CameraHigh → packetLayer = (streamType >= 3) ? 1 : 0

for (auto& [uid, addr] : m_meetingAddrs[meetingId]) {
    if (uid == senderId) continue;

    auto& st = m_receiverStates[meetingId][uid];
    int targetLayer = st.currentLayer;

    // 音频包（streamType=0）始终转发
    // 视频包：packetLayer <= targetLayer 才转发
    if (streamType == 0 || packetLayer <= targetLayer) {
        sendto(m_sock, buf, len, 0, (sockaddr*)&addr, sizeof(addr));
    }
}
```

5. **超时保护**：
```cpp
// recvThread 中定期扫描
if (now - lastCleanupMs > 5000) {
    for (auto& [meetingId, states] : m_receiverStates) {
        for (auto& [userId, st] : states) {
            if (now - st.lastUpdateMs > 10000) {
                st.currentLayer = 0;  // 10 秒无 RTCP → 降到最低层
            }
        }
    }
    lastCleanupMs = now;
}
```

**注意事项**：
- `getPacketLayer` 通过 SSRC 查 `m_ssrcTable` 获取 `streamType`，3/4 → 高层的 layer=1
- 音频包（streamType=0）永远转发，不选层
- RTCP 包也照常转发（接收端需要 SR 做时钟同步）
- `addMemberAddr` 在首次收包时自动学习地址的机制保持不变

**检查点**：改完后告诉我。

---

### Task 11: 编译配置更新

**文件**：修改 `WeMeetClient.pro`、`WeMeetServer.pro`

**实现逻辑**：
.pro 文件中添加新建的源文件。

**WeMeetClient.pro 新增**：
```
SOURCES += \
    video/simulcast_encoder.cpp

HEADERS += \
    video/simulcast_encoder.h
```

**WeMeetServer.pro**：服务端没有新增文件，只改现有文件。确保 `udp_server.h/.cpp` 已在 SOURCES 中（应该已在）。

**注意事项**：
- MinGW 32bit 编译需要先确认工具链（`export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:..."`）
- 建议 `make clean` 后重新编译

**检查点**：改完后告诉我。

---

### Task 12: 编译验证

**步骤**：

1. 客户端编译：
```bash
cd D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
make clean
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release 2>&1 | tee build.log
```

2. 服务端编译：
```bash
# 先 scp 同步代码到 VM
scp -r D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient/WeMeetServer/* hbk@<VM_IP>:~/Desktop/QtSave/WeMeetServer/
# 再在 VM 上编译
ssh hbk@<VM_IP> "cd ~/Desktop/QtSave/WeMeetServer && make clean && make"
```

3. 常见编译错误预判：
- 结构体大小不匹配 → 确认客户端+服务端 def.h 完全同步
- `sig_videoFrame` 签名不匹配 → 全项目搜索引用，统一改
- `VideoEncoder::sig_encodedData` lambda 连接 → 确认 `Qt::QueuedConnection`

**检查点**：编译结果告诉我。

---

### Task 13: 端到端测试

**步骤**：

1. 启动 VM + 确认 IP → 启动服务端
2. 启动客户端 A → 登录 → 创建会议 → 开摄像头
3. 启动客户端 B → 登录 → 加入会议
4. 验证：
   - 双方都能看到对方画面
   - 服务端日志确认双 SSRC 注册
   - RTCP RR 被服务端解析
   - 选层状态变化（初始为高层）
5. 人为构造弱网（如限速工具）：
   - 验证丢包率 > 8% 时降层
   - 验证恢复后升层
6. 屏幕共享：开/关，验证双层的 screen SSRC 工作正常
7. TCP 降级：断开 UDP → 确认只发高层

**注意事项**：
- 同机双客户端只能一个开摄像头（cam0 独占）
- 需确认 VM IP 最新

---

## 改动文件汇总

| 操作 | 文件 | 说明 |
|------|------|------|
| **新建** | `video/simulcast_encoder.h` | SimulcastEncoder 类声明 + SimulcastConfig 结构 |
| **新建** | `video/simulcast_encoder.cpp` | 多层编码管理实现 |
| 修改 | `video/camera_capture.h/.cpp` | +SimulcastEncoder 成员 + setEncoder() + 编码调用 |
| 修改 | `video/screen_capture.h/.cpp` | VideoEncoder* → SimulcastEncoder* |
| 修改 | `video/video_encoder.h/.cpp` | 无改动（方案 A，lambda 包裹） |
| 修改 | `meeting_dialog.h/.cpp` | initCameraPipe 改造 + sig_videoFrame 签名扩展 |
| 修改 | `kernel.h/.cpp` | SSRC 数组化 + registerRemoteSsrc 扩参 + RTP 路由 |
| 修改 | `network/def.h` | JOIN/CREATE/MEMBER_INFO/JOIN_NOTIFY +4 SSRC 字段 |
| 修改 | `WeMeetServer/Net/def.h` | 与客户端同步 |
| 修改 | `WeMeetServer/Net/udp_server.h` | +ReceiverState + m_receiverStates + 3 新方法 |
| 修改 | `WeMeetServer/Net/udp_server.cpp` | RTCP 解析 + 选层算法 + 转发过滤 |
| 修改 | `WeMeetServer/Kernel/kernel.h` | MemberUdpInfo 扩展 |
| 修改 | `WeMeetServer/Kernel/kernel.cpp` | registerSsrc 扩参 + MEMBER_INFO 填充 |
| 修改 | `WeMeetClient.pro` | +simulcast_encoder.cpp/.h |
