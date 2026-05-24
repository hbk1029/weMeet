# 编码优化 + VM IP 固化 + 视频帧率精确化 — 设计文档

**日期：** 2026-05-24
**状态：** 待实现
**基于：** 参考项目 `D:\Projects\VideoProject\Video-Better\12-编码优化\`

---

## 一、VM IP 固化（INADDR_ANY）

### 问题
服务端 `TCPServer::net_listen_create()` 通过 `inet_pton(AF_INET, _DEF_SERVER_IP, ...)` 绑定到具体 IP（192.168.74.135）。VM IP 在 .135/.136 之间变动时服务端启动失败。

### 方案
服务端监听 socket 绑定 `INADDR_ANY`，接受所有网络接口的连接。

**改动文件：** WeMeetServer `Net/TCPServer.cpp`

```cpp
// 改前（第 97 行附近）：
inet_pton(AF_INET, _DEF_SERVER_IP, &server_addr.sin_addr);

// 改后：
server_addr.sin_addr.s_addr = INADDR_ANY;
```

**影响范围：**
- 服务端：1 行改动，零风险
- 客户端：不变，`_DEF_SERVER_IP` 仍用于连接目标地址
- 不影响任何协议或数据结构

**验证方法：** 服务端分别在 .135 和 .136 上编译启动，客户端均能连接成功

---

## 二、视频帧率精确化

### 问题
`video_read.cpp` 定时器间隔 `1000 / FRAME_RATE - 10`（整数运算）：
- `1000 / 15 = 66`（整数截断）
- `66 - 10 = 56ms`
- 实际帧率 `1000 / 56 ≈ 17.86fps`，偏离目标 15fps

`-10` 原意是预留 10ms 处理时间，但当前已使用独立 Worker 线程采集，定时器信号直接在同一线程触发 `slot_getVideoFrame()`，不存在"定时器回调延迟 + 处理时间 = 周期"的旧假设。

### 方案
去掉 `-10` 补偿，直接使用 `1000 / FRAME_RATE`。

**改动文件：** 客户端 `VideoApi/video_read.cpp`

```cpp
// 改前（第 169 行）：
if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE - 10);

// 改后：
if (m_pTimer) m_pTimer->start(1000 / FRAME_RATE);  // 66ms，约 15.15fps
```

**影响范围：**
- 采集帧率从 ~17.86fps 回到 ~15.15fps，±0.15fps 偏差肉眼不可感知
- 编码器 `time_base={1, FRAME_RATE}` 无需改动
- 下游（网络发送、解码）无影响

**备选：** 如需精确 15fps，可用 `QElapsedTimer` 动态补偿帧间隔漂移。当前方案已满足需求，备选留作后续优化。

---

## 三、编码优化（丢帧策略 + BufferDataNode 队列）

### 问题
当前采集到编码是直通管线：
```
摄像头采集 → AR叠加 → H264Encoder::slot_encode() → sig_encodedPacket → 网络发送
```
存在问题：
1. **无背压控制**：编码器 `avcodec_send_frame` 失败（EAGAIN）时仅记日志，帧丢失不可控
2. **无帧序管理**：采集速率波动直接传递到编码阶段
3. **FrameBuffer 类已定义但未集成**：`VideoApi/frame_buffer.h` 有完整的环形缓冲实现，但未在任何管线中实例化

### 参考设计
参考项目 `12-编码优化/音视频学习-编码优化&同步-7-3.txt` 中的 `BufferDataNode` 模式：
- 采集线程（Producer）快速入队，不阻塞采集
- 消费线程（Consumer）定时从队列取帧
- **丢帧策略**：取帧时跳过所有 PTS 过期的旧帧，只保留最新帧 —— 保证实时性

### 方案

#### 3.1 增强 FrameBuffer

在现有 `FrameBuffer` 基础上新增 `popLatest()` 方法：

```cpp
// 取最新帧：跳过期旧帧，只返回队列中最新的帧
// 队列空返回 false；队列仅1帧返回该帧；队列N>1帧丢弃前N-1帧返回最新
bool popLatest(QByteArray& data, int64_t& pts);
```

保留现有 `push()` 的背压逻辑（队列满时移除最旧帧）。

#### 3.2 改造采集管线

**video_read.cpp** 采集路径改为：

```
slot_getVideoFrame()
  → AR叠加
  → 深拷贝帧数据（QByteArray + pts）
  → m_pFrameBuffer->push(data, pts)   // 入队，非阻塞
  → Q_EMIT sig_localPreviewFrame()    // 本地预览不变
```

采集不再直接调用编码器。新增编码消费定时器。

#### 3.3 新增编码消费槽

在 `Video_Read` 中新增：

```cpp
// 编码消费槽：定时从 FrameBuffer 取最新帧送入 H.264 编码器
void slot_consumeFrame();
```

实现逻辑：
```cpp
void Video_Read::slot_consumeFrame() {
    QByteArray data;
    int64_t pts;
    if (!m_pFrameBuffer->popLatest(data, pts)) return;  // 队列空，跳过
    
    // 将 data 解码为 cv::Mat，送入编码器
    // m_pH264Encoder->setPts(pts);
    // m_pH264Encoder->slot_encode(frame);
}
```

#### 3.4 定时器控制

- 采集定时器：`1000 / FRAME_RATE` ms（约 66ms，15fps）
- 编码消费定时器：`1000 / FRAME_RATE` ms（同频消费）
- 两个定时器均在同一个 Worker 线程中运行

### 数据流图

```
[摄像头] → cv::Mat frame
              │
              ▼
         [AR 萌拍叠加]
              │
              ▼
         FrameBuffer::push(QByteArray, pts)
              │
              │  ┌─── 丢帧策略（满时丢最旧）      
              ▼  ▼
         ┌──────────────┐
         │  FrameBuffer  │  环形缓冲队列 (maxSize=3)
         │  QQueue<Frame>│
         └──────┬───────┘
                │
                ▼
         FrameBuffer::popLatest()
              │
              │  ┌─── 丢帧策略（取最新，跳过期旧帧）
              ▼  ▼
         cv::Mat (最新帧)
              │
              ▼
         H264Encoder::slot_encode()
              │
              ▼
         sig_encodedPacket → TCP 网络发送
```

### 丢帧策略总结

| 场景 | 行为 | 原因 |
|------|------|------|
| 队列空 | 跳过本次编码 | 无新帧可编码 |
| 队列仅 1 帧 | 取出编码 | 正常情况 |
| 队列 N>1 帧 | 丢弃前 N-1 帧，编码最新帧 | 编码跟不上采集，牺牲旧帧保证实时性 |
| push 时队列满 | 移除最旧帧，入队新帧 | 总是保留最新数据 |

### 改动文件清单

| 文件 | 改动内容 |
|------|----------|
| `VideoApi/frame_buffer.h` | 新增 `popLatest()` 方法 |
| `VideoApi/video_read.h` | 新增 `FrameBuffer* m_pFrameBuffer`、`QTimer* m_pConsumeTimer`、`slot_consumeFrame()` 声明 |
| `VideoApi/video_read.cpp` | 采集入队 + 编码消费槽 + 双定时器管理 |
| `WeMeetServer/Net/TCPServer.cpp` | INADDR_ANY（服务端，VM 上执行） |

### 不改动的部分

- `H264Encoder` 接口不变
- `video_decoder` 不变（其内部已有独立的 `m_packetQueue`）
- `meetingdialog` 调用方不变
- 网络协议不变
- `_DEF_SERVER_IP` 宏定义保留

---

## 四、验证计划

### 编译验证
1. 客户端：`qmake → mingw32-make`，零警告
2. 服务端：`make`，零错误

### 功能验证
1. VM IP：服务端在 .135 启动，客户端正常登录/创建会议/加入会议
2. 帧率：观察日志中帧计数，确认 ~15fps（非 ~18fps）
3. 编码队列：CPU 高负载下（同时开其他应用），视频画面仍为最新帧，无逐帧延迟累积

### 回归验证
- 两个客户端加入同一会议，音视频通信正常
- 萌拍 AR 叠加正常
- AudioDSP 正常工作
