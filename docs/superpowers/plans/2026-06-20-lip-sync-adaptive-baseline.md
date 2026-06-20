# Lip-Sync 自适应基线 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用 EMA 自适应基线替换固定同步窗口，消除抖动缓冲导致的系统性卡死。

**Architecture:** `diff = captureMs - audioPos` 的正常值会因抖动缓冲深度不同而变化（~100-300ms）。用 EMA 自动学习这个正常值作为"基线"，只对偏离基线超过阈值（摄像头 ±80ms，屏幕 ±120ms）的帧介入。基线自动吸收抖动缓冲的固定偏移。

**Tech Stack:** C++17 + Qt 5.15，不引入新依赖

**改动范围:** `meetingdialog.h`（常量 + 成员）+ `meetingdialog.cpp`（两个 sync 函数），共 2 文件

---

### Task 1: 更新头文件 — 常量 + 成员

**文件:**
- Modify: `meetingdialog.h`

- [ ] **Step 1: 替换成员变量（第 157-165 行附近）**

在 `m_pRtcpManager` / `m_remoteAudioSsrc` / `m_*CaptureMs` 成员之后，找到音视频同步相关的成员和常量块，替换：

```cpp
    // 旧代码:
    // 视频帧暂存（同步等待：视频提前到达时暂存，等音频追上再渲染）
    QImage m_heldCameraImg;
    qint64 m_heldCameraMs = 0;
    qint64 m_heldStartMs = 0;              // 帧被暂存时的本地时钟（超时兜底）
    // 同步模式切换：音频停滞时切到 RTCP 时钟映射
    qint64 m_lastAudioPos = 0;             // 上一帧的音频播放位置（检测停滞用）
    int m_audioStallFrames = 0;            // 连续停滞帧数
    static constexpr int kAudioStallMax = 15;   // 停滞 15 帧（300ms@20ms）切换模式
    static constexpr int kHeldTimeoutMs = 500;  // 暂存超时（ms），超时强制渲染

    // 新代码:
    // ---- 音视频同步（自适应基线）----
    // EMA 基线自动学习 diff=videoMs-audioPos 的正常值，吸收抖动缓冲偏移
    qint64 m_syncBaselineMs = 0;
    bool m_syncBaselineFilled = false;
    // 帧暂存（视频异常超前时暂存等音频追上）
    QImage m_heldCameraImg;
    qint64 m_heldCameraMs = 0;
    qint64 m_heldStartMs = 0;
    static constexpr int kHeldTimeoutMs = 500;
    // 音频停滞检测（UDP 丢包致播放队列排空时旁路同步）
    qint64 m_lastAudioPos = 0;
    int m_audioStallFrames = 0;
    static constexpr int kAudioStallMax = 15;
```

- [ ] **Step 2: 替换私有常量（原第 191-194 行）**

```cpp
    // 旧代码:
    // 同步窗口阈值（ms）
    static constexpr int kCameraSyncEarlyMs = -80;
    static constexpr int kCameraSyncLateMs  =  50;
    static constexpr int kScreenSyncEarlyMs = -160;
    static constexpr int kScreenSyncLateMs  =  100;

    // 新代码:
    // 自适应基线同步参数
    static constexpr double kSyncEmaAlpha = 0.08;         // EMA 平滑系数（~8帧/0.5s 收敛）
    static constexpr int kSyncThresholdMs = 80;           // 摄像头偏离阈值（ms）
    static constexpr int kSyncThresholdScreenMs = 120;    // 屏幕共享偏离阈值（ms）
```

---

### Task 2: 重写 syncCameraFrame — 自适应基线

**文件:**
- Modify: `meetingdialog.cpp:360-424`

- [ ] **Step 1: 删除 inSyncWindow 静态函数（第 360-365 行）**

删除：
```cpp
// 判断视频帧是否在同步窗口内（captureMs 和 audioPos 均来自发送端同一 QElapsedTimer）
static inline bool inSyncWindow(qint64 captureMs, qint64 audioPos, int earlyMs, int lateMs)
{
    qint64 diff = captureMs - audioPos;
    return diff >= earlyMs && diff <= lateMs;
}
```

- [ ] **Step 2: 删除旧 syncCameraFrame（第 367-424 行）**

删除旧实现（当前约 58 行），替换为：

```cpp
// 自适应基线同步：摄像头帧（15fps）
// 抖动缓冲导致音频固定落后 ~100-300ms，EMA 基线自动吸收此偏移
// 仅当 diff 偏离基线超过 kSyncThresholdMs(80ms) 时才暂存或丢弃
bool MeetingDialog::syncCameraFrame(QImage& img, qint64& captureMs)
{
    // TCP 降级 → 直通
    if (captureMs == 0)
        return true;

    qint64 audioPos = audioPlaybackTimeMs();
    if (audioPos == 0)
        return true;

    // 音频停滞检测（UDP 丢包致播放队列排空）
    if (audioPos == m_lastAudioPos) {
        if (++m_audioStallFrames >= kAudioStallMax)
            return true;
    } else {
        m_audioStallFrames = 0;
        m_lastAudioPos = audioPos;
    }

    qint64 diff = captureMs - audioPos;

    // 基线初始化：首帧 diff 直接作为基线
    if (!m_syncBaselineFilled) {
        m_syncBaselineMs = diff;
        m_syncBaselineFilled = true;
        return true;
    }

    // EMA 平滑更新基线
    m_syncBaselineMs = qint64(m_syncBaselineMs * (1.0 - kSyncEmaAlpha) + diff * kSyncEmaAlpha);

    // 暂存帧超时兜底
    if (m_heldCameraMs > 0 && m_pSessionClock
        && m_pSessionClock->elapsed() - m_heldStartMs > kHeldTimeoutMs) {
        img = m_heldCameraImg;
        captureMs = m_heldCameraMs;
        m_heldCameraMs = 0;
        m_heldStartMs = 0;
        return true;
    }

    qint64 deviation = diff - m_syncBaselineMs;

    // 偏离在阈值内 → 正常帧，直通
    if (deviation >= -kSyncThresholdMs && deviation <= kSyncThresholdMs) {
        m_heldCameraMs = 0;
        return true;
    }

    if (deviation > kSyncThresholdMs) {
        // 视频异常超前（超出基线 +80ms）→ 暂存等音频追上
        if (m_heldCameraMs == 0 && m_pSessionClock)
            m_heldStartMs = m_pSessionClock->elapsed();
        m_heldCameraImg = img;
        m_heldCameraMs = captureMs;
        return false;
    }

    // deviation < -kSyncThresholdMs: 视频异常落后 → 优先输出暂存帧
    if (m_heldCameraMs > 0) {
        qint64 heldDeviation = (m_heldCameraMs - audioPos) - m_syncBaselineMs;
        if (heldDeviation >= -kSyncThresholdMs && heldDeviation <= kSyncThresholdMs) {
            img = m_heldCameraImg;
            captureMs = m_heldCameraMs;
            m_heldCameraMs = 0;
            return true;
        }
    }

    m_heldCameraMs = 0;
    return false;
}
```

---

### Task 3: 重写 syncScreenFrame — 自适应基线

**文件:**
- Modify: `meetingdialog.cpp:427-451`（旧 syncScreenFrame 位置）

- [ ] **Step 1: 删除旧实现，写入新代码**

```cpp
// 自适应基线同步：屏幕共享帧（12fps）
// 偏离阈值放宽到 ±120ms，低帧率不暂存（帧间隔 83ms，暂存无意义）
bool MeetingDialog::syncScreenFrame(QImage img, qint64 captureMs)
{
    (void)img;

    if (captureMs == 0)
        return true;

    qint64 audioPos = audioPlaybackTimeMs();
    if (audioPos == 0)
        return true;

    if (audioPos == m_lastAudioPos) {
        if (++m_audioStallFrames >= kAudioStallMax)
            return true;
    } else {
        m_audioStallFrames = 0;
        m_lastAudioPos = audioPos;
    }

    if (!m_syncBaselineFilled)
        return true;

    qint64 diff = captureMs - audioPos;
    m_syncBaselineMs = qint64(m_syncBaselineMs * (1.0 - kSyncEmaAlpha) + diff * kSyncEmaAlpha);

    qint64 deviation = diff - m_syncBaselineMs;
    return deviation >= -kSyncThresholdScreenMs && deviation <= kSyncThresholdScreenMs;
}
```

---

### Task 4: 更新 clearRemoteVideo — 重置基线

**文件:**
- Modify: `meetingdialog.cpp:522-533`（clearRemoteVideo 函数）

- [ ] **Step 1: 新增基线重置**

在 `clearRemoteVideo` 函数中（约第 526 行 `m_heldCameraMs = 0` 附近），增加基线重置：

```cpp
    // 旧:
    m_heldCameraMs = 0;  // 音视频同步：清除暂存帧

    // 新:
    m_heldCameraMs = 0;
    m_heldStartMs = 0;
    m_syncBaselineFilled = false;  // 远端切换时基线重建（新发送端时钟不同）
```

---

### Task 5: 编译验证

- [ ] **Step 1: 全量编译**

```bash
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
cd /d/Projects/dev-projects/cpp/qt/demo/WeMeetClient
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release 2>&1 | grep -c "error:"
```

预期输出: `0`

---

### Task 6: 端到端验证

- [ ] **Step 1: 确认服务端运行**

```bash
ssh hbk@192.168.91.197 "pgrep WeMeetServer && echo OK"
```

- [ ] **Step 2: 启动两个客户端**

```bash
powershell -Command "Start-Process 'D:\Projects\dev-projects\cpp\qt\demo\WeMeetClient\release\WeMeetClient.exe'"
powershell -Command "Start-Process 'D:\Projects\dev-projects\cpp\qt\demo\WeMeetClient\release\WeMeetClient.exe'"
```

- [ ] **Step 3: 手动验证清单**
  1. A（11111111111）创建会议，开麦克风 + 摄像头
  2. B（22222222222）加入，观察画面不卡死
  3. A 说话 → B 口型基本同步
  4. A 开关屏幕共享 → B 画面切换正常
  5. 全程无黑屏或冻结

---

### 算法对比

| | 老策略（固定窗口） | 新策略（自适应基线） |
|---|---|---|
| 判断标准 | `diff > 50ms` 暂存 | `|diff - 基线| > 80ms` 暂存 |
| 基线来源 | 无（暗含 diff≈0 为正常） | EMA 自动学习 |
| 抖动缓冲 100ms | ❌ 全暂存 (`100 > 50`) | ✅ 直通 (`|100-100| ≈ 0`) |
| 网络突发 +200ms | ✅ 暂存 | ✅ 暂存 (`200 > 80`) |
| 音频停滞 | ✅ 旁路 | ✅ 旁路（逻辑不变） |
| 暂存超时 500ms | ✅ 兜底 | ✅ 兜底（逻辑不变） |

### 净变更

| 文件 | 增 | 删 | 净 |
|------|----|----|----|
| `meetingdialog.h` | +9 行 | -8 行 | +1 |
| `meetingdialog.cpp` | +65 行 | -60 行 | +5 |

删除: `inSyncWindow` 函数 + 4 个固定窗口常量 + 旧 sync 逻辑
新增: 3 个自适应参数 + `m_syncBaselineMs`/`m_syncBaselineFilled` + EMA 基线逻辑
保留: `m_heldCameraImg/Ms`、`m_heldStartMs`、`m_lastAudioPos`、`m_audioStallFrames`、`kAudioStallMax`、`kHeldTimeoutMs`
