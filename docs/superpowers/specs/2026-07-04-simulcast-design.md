# Simulcast 多层视频编码 + SFU 选层转发 设计文档

**日期**: 2026-07-04
**状态**: 已确认

---

## 概述

摄像头和屏幕共享各产生 2 层不同分辨率的 H.264 码流（Simulcast）。SFU 服务端解析每个接收端的 RTCP RR 报告，根据丢包率和抖动为每个接收端独立选择转发哪一层。

---

## 一、整体架构

```
发送端 A                                     SFU 服务端                          接收端 B
────────                                    ────────                           ────────
CameraCapture                               UDPServer                          UdpClientMediator
  │                                        ┌─RTCP解析──每接收端带宽评估          │
  └→ SimulcastEncoder                      │   │                               ├─ 高层流 → VideoDecoder → 渲染
       ├─ VideoEncoder(low)  ──RTP──→     │   ├─ 选层决策                      ├─ 低层流 → VideoDecoder → 渲染
       └─ VideoEncoder(high) ──RTP──→     │   │   │                           │
                                          │   └─ 按决策转发或丢弃              │
ScreenCapture                             │                                    │
  └→ SimulcastEncoder                     └────────────────────────────────────┘
       ├─ VideoEncoder(low)  ──RTP──→
       └─ VideoEncoder(high) ──RTP──→
```

### 各层参数

| 源 | 层 | 分辨率 | 帧率 | 码率 |
|---|---|---|---|---|
| 摄像头 | 低层 | 320×240 | 15fps | 300kbps |
| 摄像头 | 高层 | 640×480 | 15fps | 2Mbps |
| 屏幕共享 | 低层 | 480×270 | 8fps | 400kbps |
| 屏幕共享 | 高层 | 960×540 | 8fps | 2Mbps |

---

## 二、SimulcastEncoder（新建文件 `video/simulcast_encoder.h/.cpp`）

### 2.1 职责

管理 N 个 VideoEncoder，对上游（CameraCapture/ScreenCapture）透明，对下游（kernel RTP 发送）统一路由。

### 2.2 接口

```cpp
class SimulcastEncoder : public QObject {
    Q_OBJECT
public:
    explicit SimulcastEncoder(QObject* parent = nullptr);
    ~SimulcastEncoder();

    // init: 创建内部 N 个 VideoEncoder + 独立 Worker 线程
    void init(const SimulcastConfig& cfg);
    void start();
    void stop();

public slots:
    void slot_encodeFrame(QImage img);    // 主线程→缩放→分发到各层编码
    void slot_requestKeyFrame();          // 所有层同时触发 IDR
    void slot_setBitrate(int layer, int bitrate);  // 逐层调码率

signals:
    // layer: 0=低层, 1=高层
    void sig_encodedData(QByteArray data, int layer, qint64 captureMs);
};
```

### 2.3 SimulcastConfig

```cpp
struct SimulcastConfig {
    int layerCount = 2;          // 层数（预留 3 层扩展）
    struct Layer {
        int width;
        int height;
        int fps;
        int bitrate;             // bps
    };
    Layer layers[3];             // 最多 3 层
};
```

### 2.4 slot_encodeFrame 核心逻辑

```cpp
void SimulcastEncoder::slot_encodeFrame(QImage img) {
    // 高层：原分辨率直送
    invokeEncode(1, img);

    // 低层：缩放到目标分辨率
    QImage low = img.scaled(cfg.layers[0].width, cfg.layers[0].height,
                            Qt::IgnoreAspectRatio, Qt::FastTransformation);
    invokeEncode(0, low);
}
```

### 2.5 线程模型

- SimulcastEncoder 本身在主线程（接收 slot_encodeFrame）
- 内部 VideoEncoder 各自在独立 Worker 线程
- `invokeEncode` 通过 `QMetaObject::invokeMethod` 跨线程投递
- `slot_requestKeyFrame` 用 `invokeMethod` 同时触发所有编码器的 IDR 请求（保证切换层时关键帧对齐）

### 2.6 TCP 降级

TCP 路径不需要多层，SimulcastEncoder 在检测到 TCP 降级时只发送高层流（layer=1），跳过低层编码以节省 CPU。

---

## 三、RTP/协议扩展

### 3.1 SSRC 分配规则

每人每源 2 个 SSRC：

```
摄像头:    ssrcCameraLow, ssrcCameraLow + 1 (= ssrcCameraHigh)
屏幕共享:  ssrcScreenLow, ssrcScreenLow + 1 (= ssrcScreenHigh)
音频:      ssrcAudio (不变，仍为 1 个)
```

### 3.2 协议结构体变更（客户端 Net/def.h + 服务端 Net/def.h）

```cpp
// _STRU_MEETING_JOIN_RQ / _STRU_MEETING_CREATE_RQ / MEMBER_INFO
struct _STRU_MEETING_JOIN_RQ {
    // ... 原有字段 ...
    unsigned short udpPort;
    unsigned int   ssrcAudio;
    unsigned int   ssrcCameraLow;    // 改：原 ssrcCamera
    unsigned int   ssrcCameraHigh;   // 新增
    unsigned int   ssrcScreenLow;    // 改：原 ssrcScreen
    unsigned int   ssrcScreenHigh;   // 新增
};
```

### 3.3 客户端 kernel.cpp 改动

- `generateSsrc()` 返回偶数 BaseSSRC
- BaseSSRC 用于音频，+1/+2 给 Camera Low/High，+3/+4 给 Screen Low/High
- `registerRemoteSsrc()` 按新字段注册所有 SSRC
- TCP 降级路径：检测到 UDP 不可用 → SimulcastEncoder 只发高层

### 3.4 服务端 kernel.cpp 改动

- `MemberUdpInfo` 新增 `ssrcCameraHigh/ssrcScreenHigh`
- `m_mapMemberUdp` 存储 + JOIN/CREATE/MEMBER_INFO 读写新字段
- `UDPServer::registerSsrc()` 注册所有 SSRC

---

## 四、SFU 选层转发

### 4.1 数据结构（服务端 UDPServer.h）

```cpp
struct ReceiverState {
    float    lossRate = 0.0f;       // 当前丢包率 (0.0 ~ 1.0)
    float    jitterMs = 0.0f;       // 当前抖动 (ms)
    int      currentLayer = 1;      // 当前选中层 (0=低, 1=高)
    int      highLossCount = 0;     // 连续高丢包计数
    int      lowLossCount = 0;      // 连续低丢包计数
    uint64_t lastUpdateMs = 0;      // 上次 RTCP 更新时间

    bool isSingleStream = false;    // 单层流（旧客户端），不选层
};

// meetingId → (userId → ReceiverState)
map<uint64_t, map<uint64_t, ReceiverState>> m_receiverStates;
```

### 4.2 选层算法（UDPServer 新增方法）

降层触发（任一满足）：
- 丢包率 > 8% 连续 2 次 RTCP RR
- jitter > 50ms

升层触发（全部满足）：
- 丢包率 < 2% 连续 5 次 RTCP RR
- jitter < 20ms

```cpp
void UDPServer::updateReceiverState(uint64_t meetingId, uint64_t userId,
                                     float fracLost, float jitterMs) {
    auto& st = m_receiverStates[meetingId][userId];
    st.lossRate    = fracLost / 256.0f;
    st.jitterMs    = jitterMs;
    st.lastUpdateMs = nowMs();

    if (st.isSingleStream) return;  // 单层流不选层

    if (st.lossRate > 0.08f || st.jitterMs > 50.0f) {
        st.highLossCount++;
        st.lowLossCount = 0;
        if (st.highLossCount >= 2 && st.currentLayer > 0) {
            st.currentLayer--;
            st.highLossCount = 0;
        }
    } else if (st.lossRate < 0.02f && st.jitterMs < 20.0f) {
        st.lowLossCount++;
        st.highLossCount = 0;
        if (st.lowLossCount >= 5 && st.currentLayer < MAX_LAYER) {
            st.currentLayer++;
            st.lowLossCount = 0;
        }
    } else {
        st.highLossCount = 0;
        st.lowLossCount = 0;
    }
}
```

### 4.3 转发时应用选层

```cpp
// UDPServer::recvThread 收包循环中
int packetLayer = getPacketLayer(packet);  // 从 SSRC 查

for (auto& [uid, addr] : m_meetingAddrs[meetingId]) {
    if (uid == senderId) continue;

    auto& st = m_receiverStates[meetingId][uid];
    int targetLayer = st.currentLayer;

    // 低层必发（layer=0），高层仅目标层≥1 时转发
    if (packetLayer <= targetLayer) {
        sendto(packet, addr);
    }
}
```

### 4.4 RTCP 解析（SFU 新能力）

当前 SFU 在 `recvThread` 中通过 PT 区分 RTCP 包，只修正 SSRC 偏移后透明转发。需要新增：解析 RTCP RR 包中的 `fractionLost` 和 `jitter` 字段，调用 `updateReceiverState()`。

### 4.5 超时保护

接收端 10 秒无 RTCP RR → 强制重置为最低层（`currentLayer=0`）。

---

## 五、接收端

### 5.1 解码路由

接收端的 UdpClientMediator 按 SSRC 注册回调，每个 SSRC 独立 VideoDecoder。与当前多路解码架构完全兼容——只是在 `registerRemoteSsrc` 时多注册了一个 SSRC。

### 5.2 接收端不需要改的地方

- VideoDecoder 接口不变
- OpenGLRenderer 接口不变
- MeetingDialog 的卡片列表和管理逻辑不变
- MediaRecorder 不变

### 5.3 要注意的点

当 SFU 切换层时，接收端会突然从高层流收到低层流（或反过来）。因为**层切换时 SimulcastEncoder 已经做了 IDR 对齐**，新层的第一帧就是关键帧，解码器可以直接刷新。

---

## 六、文件改动清单

| 操作 | 文件 | 说明 |
|------|------|------|
| **新建** | `video/simulcast_encoder.h` | SimulcastEncoder 类声明 + SimulcastConfig 结构 |
| **新建** | `video/simulcast_encoder.cpp` | 多层编码管理实现 |
| 修改 | `video/video_encoder.h/.cpp` | 信号签名改为 `sig_encodedData(QByteArray, int layer)`（layer 槽位预留） |
| 修改 | `video/camera_capture.h/.cpp` | VideoEncoder* → SimulcastEncoder* |
| 修改 | `video/screen_capture.h/.cpp` | VideoEncoder* → SimulcastEncoder* |
| 修改 | `meeting_dialog.h/.cpp` | 创建 SimulcastEncoder 替代 VideoEncoder，信号连接适配 |
| 修改 | `kernel.h/.cpp` | SSRC 生成/注册适配多层，RTP 发送路由 layer→SSRC |
| 修改 | `Net/def.h`（客户端） | JOIN/CREATE/MEMBER_INFO 新增 2 个 SSRC 字段 |
| 修改 | `Net/def.h`（服务端） | 与客户端同步 |
| 修改 | `Net/rtp_packeter.h/.cpp` | 暂不变（SSRC 由 kernel 层设置，packet 本身不区分层） |
| 修改 | `WeMeetServer/Net/udp_server.h` | +ReceiverState + m_receiverStates + 3 个新方法 |
| 修改 | `WeMeetServer/Net/udp_server.cpp` | RTCP 解析 + 选层算法 + 转发过滤 |
| 修改 | `WeMeetServer/Kernel/Kernel.h` | MemberUdpInfo 扩展 |
| 修改 | `WeMeetServer/Kernel/Kernel.cpp` | SSRC 注册适配新字段 |
| 修改 | `WeMeetClient.pro` | 添加 simulcast_encoder 文件 |

---

## 七、自审

- **占位符检查**：无 TBD/TODO 残留
- **一致性**：协议改动客户端+服务端对称；SSRC 命名规则统一
- **范围**：仅涉及编码层和 SFU 转发层，不碰解码器/渲染/录制
- **歧义检查**：层切换的 IDR 对齐在 SimulcastEncoder 层保证，SFU 不处理
