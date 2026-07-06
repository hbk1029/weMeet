# 音视频追帧同步设计

## 动机

当前音视频同步基础设施已全部就位（`audioSyncDiff`、`audioPlaybackTimeMs`、`PendingFrame` 队列、captureMs 全管线贯穿、IDR 请求链路），但解码 lambda 中未调用同步逻辑。实际生效的只是帧率限速闸门（40ms/66ms），没有音频时钟参与的主动丢帧/暂存调度。

本次改动：新建 `Syncer` 类替代散落的旧同步代码，在三条解码路径接入统一的追帧策略。

## 架构

```
解码帧 (带 captureMs + ssrc)
       │
       ▼
Syncer::decide(videoSsrc, audioSsrc, captureMs, isScreen)
       │
       ├── Render  → 直接渲染 + 重置丢帧计数 + 排空暂存队列
       ├── Enqueue → 推入 PendingFrame 暂存（上限 12，超时 1000ms）
       └── Drop    → 丢帧计数 +1，连续 ≥3 → 触发 IDR 请求

slot_renderTick (33ms)
  遍历 m_pendingFrames → Syncer::decide → Render/Enqueue/Drop
```

## Syncer 类

**文件**: `video/syncer.h`

纯逻辑类，非 QObject，不持有队列、不碰 UI。

```
class Syncer {
public:
    enum Action { Render, Enqueue, Drop };

    void setAudioClock(function<qint64()> clock);
    void setBufferTime(function<qint64()> getBufMs);
    void setRtcpManager(RtcpManager* rtcp);
    void setIdrCallback(function<void(unsigned int ssrc, bool isScreen)> cb);

    Action decide(unsigned int videoSsrc, unsigned int audioSsrc,
                  qint64 captureMs, bool isScreen);
    void resetDrops(unsigned int videoSsrc);
};
```

### decide() 逻辑

1. captureMs == 0（无时间戳）→ Render
2. 取音频播放位置 + 缓冲深度
3. 计算 offset：
   - 优先：NTP 映射 → `videoArrival - audioArrival`（接收端时钟域，对称窗口）
   - 回退：`captureMs - (audioTime - bufferMs)`（发送端时钟域，bufferMs 偏置窗口）
4. `|offset| ≤ window` → Render，重置丢帧计数
5. `offset > window` → Enqueue（帧超前，暂存等音频追上）
6. `offset < -window` → Drop，丢帧计数 +1，连续 ≥3 → 回调 idrCallback

### 同步窗口

| 流类型 | 窗口 |
|--------|------|
| 摄像头 | ±200ms |
| 屏幕共享 | ±250ms |

## 改动清单

### 新建

| 文件 | 说明 |
|------|------|
| `video/syncer.h` | Syncer 类声明，~40 行 |

### 修改

| 文件 | 改动 |
|------|------|
| `meeting_dialog.h` | +Syncer 成员，+`slot_renderTick` 恢复实现，删帧率闸门常量/变量，`PendingFrame` 结构简化 |
| `meeting_dialog.cpp` | 删 `audioSyncDiff`/`syncScreenFrame`/`isAudioStalled`，三个解码 lambda 接入 Syncer，恢复 `slot_renderTick` |
| `video_decoder.h` | `sig_decodedData(QImage)` → `sig_decodedData(QImage, qint64 captureMs)` |
| `video_decoder.cpp` | emit 传 captureMs |

### 删除

- `audioSyncDiff()` 静态函数 → 被 Syncer 替代
- `syncScreenFrame()` → 同上
- `isAudioStalled()` → 移入 Syncer 内部
- `m_lastScreenRenderMs` / `m_lastCameraRenderMs` / `m_lastCardRender` → 帧率闸门被节拍器替代
- `SCREEN_FRAME_INTERVAL_MS` / `CAMERA_FRAME_INTERVAL_MS` / `CARD_RENDER_INTERVAL_MS` → 同上
- `SYNC_WINDOW_CAMERA_MS` / `SYNC_WINDOW_SCREEN_MS` → 常量移入 Syncer

## 参数速查

| 参数 | 值 |
|------|-----|
| 摄像头同步窗口 | ±200ms |
| 屏幕共享同步窗口 | ±250ms |
| 暂存队列上限 | 12 帧 |
| 暂存超时 | 1000ms |
| 触发 IDR 阈值 | 连续丢弃 ≥3 帧非关键帧 |
| 节拍器周期 | 33ms |
| 音频停滞阈值 | 15 帧 |

## 验证

- [ ] 编译通过 (MinGW 32bit release)
- [ ] 单人会议：摄像头画面流畅，口型无明显偏差
- [ ] 双人会议：两人摄像头画面均流畅
- [ ] 屏幕共享：延时 <300ms 内可见变化
- [ ] 人为丢包（net_proxy.py）：追帧日志显示丢弃 + IDR 触发
- [ ] 暂停/恢复摄像头：画面无残留
- [ ] 录制功能不受影响
