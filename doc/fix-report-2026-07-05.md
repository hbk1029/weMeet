# 视频延迟修复报告 — 2026-07-05

## 问题

B 端观看 A 端视频有 ~1 秒延迟，且画面偶尔卡顿/重复。

## 根因链

```
RtpRetrans 序列号回绕误报（16-bit FU-A 分片场景）
  → NACK 洪水（49075 次重传请求）
    → A 端主线程被重传淹没
      → 采集帧率 25→7.8fps
        → FFmpeg 帧级多线程（thread_count=0）每路缓冲 7 帧
          → 10fps 时 7 帧 ≈ 700ms 延迟
            → 摄像头+屏幕双路 → 延迟叠加 → ~1 秒
```

## 修复

### 🔴 根因 1：RtpRetrans NACK 洪水

- **文件**：`Mediator/udp_client_mediator.cpp`
- **问题**：FU-A 分片使 RTP 序列号每 ~90 秒回绕一次，`checkLoss()` 误报 3 万+ 丢包，触发洪水式 NACK 重传
- **修复**：禁用 `RtpRetrans::onPacketReceived()` 调用（注释掉），待修复回绕检测后重新启用
- **影响**：主线程释放 33% CPU，采集帧率从 7.8 恢复到 ~20fps

### 🔴 根因 2：FFmpeg 帧级多线程缓冲

- **文件**：`video/video_encoder.cpp`、`video/video_decoder.cpp`
- **问题**：`thread_count=0`（自动）启用帧级多线程，每路编解码器内部缓冲 (N-1) 帧才输出。8 核→7 帧缓冲×双路=14 帧延迟
- **修复**：改为 `thread_count=1` + `AV_CODEC_FLAG_LOW_DELAY`，消除帧级缓冲
- **影响**：延迟从 ~700ms 降到 ~50ms

### 🟡 修复 3：SimulcastEncoder 时间戳竞争

- **文件**：`video/video_encoder.h/.cpp`、`video/simulcast_encoder.h/.cpp`
- **问题**：`m_currentCaptureMs` 共享原子变量，编码器回调排队期间被新帧覆盖
- **修复**：captureMs 改为随 QImage 帧数据穿过 `invokeMethod`→编码→信号全链路，每帧携带自己的时间戳

### 🟡 修复 4：屏幕采集主线程过载

- **文件**：`video/screen_capture.h/.cpp`
- **问题**：`grabWindow` + 缩放 + 转换全在主线程，与摄像头采集竞争 CPU
- **修复**：拆分 `ScreenCaptureWorker` 到独立 QThread，主线程只做 grabWindow，缩放/转换/编码在工作线程

### 🟢 修复 5：UDP Socket 非阻塞

- **文件**：`network/udp_client.cpp`
- **问题**：UDP socket 默认阻塞模式，`sendto()` 可能阻塞主线程
- **修复**：`ioctlsocket(FIONBIO)` 非阻塞 + `select()` 接收等待

## 修改文件清单

| 文件 | 改动 |
|------|------|
| `Mediator/udp_client_mediator.cpp` | 禁用 RtpRetrans::onPacketReceived |
| `video/video_encoder.h` | sig_encodedData/slot_encode 签名加 captureMs，thread_count=1 |
| `video/video_encoder.cpp` | slot_encode 转发 captureMs，thread_count=1 |
| `video/video_decoder.cpp` | thread_count=1 + AV_CODEC_FLAG_LOW_DELAY |
| `video/simulcast_encoder.h` | 删除 m_currentCaptureMs 原子变量 |
| `video/simulcast_encoder.cpp` | invokeMethod 传 captureMs，lambda 从信号参数读取 |
| `video/screen_capture.h` | 新增 ScreenCaptureWorker 类，分拆主线程/工作线程 |
| `video/screen_capture.cpp` | 工作线程架构实现 |
| `network/udp_client.cpp` | FIONBIO 非阻塞 + select 接收循环 |
| `meeting_dialog.cpp` | 移除麦克风默认自动启动 |

## 诊断过程关键数据

| 指标 | 修复前 | 修复后 |
|------|--------|--------|
| A 端 NACK_RESEND 次数 | 49,075 | 0 |
| 采集帧率 | 7.8 fps | ~20 fps |
| 端到端延迟（wall clock 计算） | ~1 秒 | ~56ms |
| 主线程 CPU 占用（A 端） | ~100% | ~60% |
