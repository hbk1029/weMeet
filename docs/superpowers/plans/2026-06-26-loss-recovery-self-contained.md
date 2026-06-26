# RtpRetrans 自闭环丢包恢复 实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标:** 将丢包检测→NACK重传→IDR升级三层逻辑封装到 RtpRetrans 内部，对齐 WebRTC NackModule 自闭环模式

**架构:** RtpRetrans 升级为 QObject，`onPacketReceived()` 替代 `checkLoss()`+callback，内部状态机自动决策 NACK 重试次数→升级 IDR。Kernel 只做信号连接（传输），不参与决策。

**技术栈:** C++11, Qt 5.15, QObject signals/slots

**服务端:** 零改动

---

### 文件结构

```
RtpRetrans（QObject，自闭环）
  ┌─────────────────────────────────────┐
  │ onPacketReceived(ssrc, seq)         │ ← UdpClientMediator 每包调用
  │   ↓ checkLoss() [private]           │
  │   ↓ 有丢包 → NACK 状态机            │
  │   ↓ retries≥3 → emit requestKeyFrame│
  │                                     │
  │ signals:                            │
  │  sig_sendNack(ssrc,first,count)    │ → Kernel::lambda → TCP
  │  sig_requestKeyFrame(ssrc)          │ → Kernel::lambda → TCP IDR
  │                                     │
  │ savePacket/getPacket [不变]         │
  └─────────────────────────────────────┘
```

| 文件 | 职责 | 改动 |
|------|------|------|
| `Net/rtp_retrans.h` | QObject 升级 + NACK 状态机声明 | 重写 |
| `Net/rtp_retrans.cpp` | onPacketReceived + checkLoss(私有) + 状态机 | 重写 |
| `Mediator/udp_client_mediator.h` | 删除 LossCallback | -5 行 |
| `Mediator/udp_client_mediator.cpp` | checkLoss+callback → 单行 onPacketReceived | -3 行 |
| `kernel.h` | +m_remoteScreenSsrc, -sendNack | +2/-1 行 |
| `kernel.cpp` | 删 lossCallback lambda+sendNack, 加 2 个 connect | -30/+18 行 |

---

### Task 1: 升级 rtp_retrans.h → QObject + 新接口

**文件:**
- 修改: `Net/rtp_retrans.h` (全部重写)

- [ ] **Step 1: 重写头文件**

```cpp
#pragma once
#include <QObject>
#include <QByteArray>
#include <map>
#include <QMutex>
using namespace std;

// 丢包恢复自闭环模块（对齐 WebRTC NackModule）
// 收包端：检测 seq 间隙 → NACK 重传 → 连续失败升级 IDR
// 发包端：环形缓冲保存已发 RTP 包，供对端 NACK 重传查询
class RtpRetrans : public QObject
{
    Q_OBJECT
public:
    static constexpr int MAX_BUFFER_SIZE  = 256;   // 每个 SSRC 环形缓冲容量
    static constexpr int MAX_NACK_RETRIES = 3;     // NACK 连续失败阈值

    struct LossRange {
        unsigned short startSeq  = 0;
        unsigned short lossCount = 0;
    };

    explicit RtpRetrans(QObject* parent = nullptr) : QObject(parent) {}

    // ---- 发送端（不变）----
    void savePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    QByteArray getPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端 ----
    // 每收到一个 RTP 包调用一次，内部自闭环处理丢包 → NACK → IDR
    void onPacketReceived(unsigned int ssrc, unsigned short seq);

    void cleanSsrc(unsigned int ssrc);

signals:
    // 向外层请求发送 NACK（Kernel 填 meetingId 后 TCP 发出）
    void sig_sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count);
    // NACK 连续失败 3 次 → 升级请求 IDR（Kernel 查 userId/videoSource 后 TCP 发出）
    void sig_requestKeyFrame(unsigned int ssrc);

private:
    // 检测 seq 间隙（逻辑与旧的 checkLoss 完全一致，仅改为 private）
    LossRange checkLoss(unsigned int ssrc, unsigned short seq);

    // ---- 发送端数据结构（不变）----
    struct StoredPacket {
        unsigned short seq;
        QByteArray     data;
    };
    struct RingBuf {
        StoredPacket packets[MAX_BUFFER_SIZE];
        int          writePos = 0;
        int          count    = 0;
    };

    // ---- 接收端状态 ----
    struct ReceiverState {
        unsigned short lastSeq   = 0;
        bool           isStarted = false;
    };

    // NACK 重试追踪
    struct NackState {
        unsigned short firstLostSeq = 0;
        unsigned short count        = 0;
        int           retries       = 0;
    };

    map<unsigned int, RingBuf>       m_senders;
    map<unsigned int, ReceiverState> m_receivers;
    map<unsigned int, NackState>     m_nackTracker;
    mutable QMutex m_mutex;
};
```

- [ ] **Step 2: 验证头文件自洽**

检查点：
- `Q_OBJECT` 宏 → MOC 需要生成 `moc_rtp_retrans.cpp`
- `MAX_NACK_RETRIES = 3` 常量
- `signals:` 中两个信号参数类型与 Kernel 端 connect lambda 一致
- `checkLoss()` 移至 private，仅供 `onPacketReceived` 内部调用

---

### Task 2: 重写 rtp_retrans.cpp → 状态机实现

**文件:**
- 修改: `Net/rtp_retrans.cpp` (全部重写)

- [ ] **Step 1: 写入新实现**

```cpp
#include "rtp_retrans.h"
#include <QMutexLocker>

// =========================================================================
// 发送端：缓存已发出的 RTP 包（不变）
// =========================================================================

void RtpRetrans::savePacket(unsigned int ssrc, unsigned short seq,
                             const QByteArray& rtpPacket)
{
    QMutexLocker lock(&m_mutex);
    RingBuf& buf = m_senders[ssrc];

    buf.packets[buf.writePos].seq  = seq;
    buf.packets[buf.writePos].data = rtpPacket;
    buf.writePos = (buf.writePos + 1) % MAX_BUFFER_SIZE;
    if (buf.count < MAX_BUFFER_SIZE)
        buf.count++;
}

QByteArray RtpRetrans::getPacket(unsigned int ssrc, unsigned short seq)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_senders.find(ssrc);
    if (it == m_senders.end()) return {};

    RingBuf& buf = it->second;
    if (buf.count <= 0) return {};

    int oldest = (buf.count >= MAX_BUFFER_SIZE) ? buf.writePos : 0;

    for (int i = 0; i < buf.count; i++) {
        int idx = (oldest + i) % MAX_BUFFER_SIZE;
        if (buf.packets[idx].seq == seq)
            return buf.packets[idx].data;
    }
    return {};
}

// =========================================================================
// 接收端：丢包检测（private，逻辑与旧版完全一致）
// =========================================================================

RtpRetrans::LossRange RtpRetrans::checkLoss(unsigned int ssrc, unsigned short seq)
{
    QMutexLocker lock(&m_mutex);
    auto& state = m_receivers[ssrc];

    if (!state.isStarted) {
        state.lastSeq   = seq;
        state.isStarted = true;
        return {0, 0};
    }

    unsigned short prevSeq = state.lastSeq;
    int diff = static_cast<int>(seq) - static_cast<int>(prevSeq);

    // 重复包
    if (diff == 0) return {0, 0};

    // 乱序/晚到/重传（不更新 lastSeq）
    if (diff < 0 && diff > -32768) return {0, 0};

    // 16-bit 序号回绕
    if (diff < -32768) {
        int gap = (65535 - prevSeq) + seq;
        state.lastSeq = seq;
        if (gap > 0)
            return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(gap) };
        return {0, 0};
    }

    // 正常递增
    state.lastSeq = seq;

    if (diff == 1) return {0, 0};

    return { static_cast<unsigned short>(prevSeq + 1), static_cast<unsigned short>(diff - 1) };
}

// =========================================================================
// 接收端：丢包恢复状态机（核心新增逻辑）
// =========================================================================

void RtpRetrans::onPacketReceived(unsigned int ssrc, unsigned short seq)
{
    LossRange loss = checkLoss(ssrc, seq);

    if (loss.lossCount > 0) {
        // 检测到丢包 → 立即发 NACK 重传
        Q_EMIT sig_sendNack(ssrc, loss.startSeq, loss.lossCount);

        QMutexLocker lock(&m_mutex);
        NackState& ns = m_nackTracker[ssrc];
        ns.firstLostSeq = loss.startSeq;
        ns.count        = loss.lossCount;
        ns.retries++;

        if (ns.retries >= MAX_NACK_RETRIES) {
            Q_EMIT sig_requestKeyFrame(ssrc);
            ns.retries = 0;  // 升级后重置，等下一轮
        }
    } else {
        // 正常收包 → 复位重试计数
        QMutexLocker lock(&m_mutex);
        auto it = m_nackTracker.find(ssrc);
        if (it != m_nackTracker.end())
            it->second.retries = 0;
    }
}

// =========================================================================
// 清理
// =========================================================================

void RtpRetrans::cleanSsrc(unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    m_senders.erase(ssrc);
    m_receivers.erase(ssrc);
    m_nackTracker.erase(ssrc);
}
```

- [ ] **Step 2: 检查点**

- `checkLoss` 逻辑逐行与旧版一致（只是移入 private）
- `onPacketReceived` 状态机：丢包→NACK→retries++→≥3→IDR
- 正常包到达 → retries=0 复位
- `cleanSsrc` 三张表都清理

---

### Task 3: 简化 UdpClientMediator

**文件:**
- 修改: `Mediator/udp_client_mediator.h:44-48` (删 LossCallback)
- 修改: `Mediator/udp_client_mediator.cpp:102-107` (checkLoss+callback → onPacketReceived)

- [ ] **Step 1: udp_client_mediator.h — 删除 LossCallback**

删除以下行：
```cpp
    // NACK 丢包检测：lossDetected(ssrc, firstLost, count)
    using LossCallback = std::function<void(unsigned int ssrc, unsigned short firstLost, unsigned short count)>;
    void setLossCallback(LossCallback cb) { m_lossCallback = move(cb); }
```

以及 private 中的：
```cpp
    LossCallback m_lossCallback;
```

同时删除不再需要的 `#include <functional>`（因为 LossCallback 是唯一的 std::function 使用者）。
检查：`<functional>` 是否还有其他地方使用？如果没有，删除该 include。

- [ ] **Step 2: udp_client_mediator.cpp — 替换丢包检测调用**

将第 102-107 行：
```cpp
    // 视频丢包检测
    if (m_pRtpRetrans && m_lossCallback && hdr.ssrc > 0 && hdr.pt != PT_OPUS) {
        auto range = m_pRtpRetrans->checkLoss(hdr.ssrc, hdr.seq);
        if (range.lossCount > 0)
            m_lossCallback(hdr.ssrc, range.startSeq, range.lossCount);
    }
```

替换为：
```cpp
    // 视频丢包检测 + NACK 重传 + IDR 升级（RtpRetrans 自闭环）
    if (m_pRtpRetrans && hdr.ssrc > 0 && hdr.pt != PT_OPUS) {
        m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
    }
```

---

### Task 4: 精简 Kernel

**文件:**
- 修改: `kernel.h:139` — 删除 `sendNack` 声明
- 修改: `kernel.h` — 新增 `m_remoteScreenSsrc` 成员
- 修改: `kernel.cpp:197-217` — 删 lossCallback lambda，加 2 个 connect
- 修改: `kernel.cpp:353-365` — 删除 `sendNack` 函数定义
- 修改: `kernel.cpp:259-` — `registerRemoteSsrc` 中追加一行

- [ ] **Step 1: kernel.h — 删除 sendNack，新增 m_remoteScreenSsrc**

删除第 139 行：
```cpp
    void sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count);  // 发送 NACK 请求
```

在 `m_remoteScreenSsrc` 相关位置（靠近其他 SSRC 成员，第 91 行附近）新增：
```cpp
    unsigned int m_remoteScreenSsrc = 0;  // 远端屏幕共享 SSRC（用于 IDR 请求时判断 videoSource）
```

- [ ] **Step 2: kernel.cpp — 删除 sendNack 实现**

删除第 353-365 行（整个 `sendNack` 函数）：
```cpp
// NACK 丢包重传请求发送
void Kernel::sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count)
{
    if (!m_pTcpMediator || m_currentMeetingId == 0) return;
    _STRU_MEETING_NACK_RQ nack;
    nack.type = _DEF_MEETING_NACK_RQ;
    nack.meetingId = m_currentMeetingId;
    nack.ssrc = ssrc;
    nack.firstLostSeq = firstLost;
    nack.count = count;
    m_pTcpMediator->sendData(reinterpret_cast<const char*>(&nack), sizeof(nack));
    TRACE("NACK_SEND ssrc=%u firstLost=%u count=%u", ssrc, firstLost, count);
}
```

- [ ] **Step 3: kernel.cpp — 替换 initRtcp 中的 lossCallback**

删除第 197-217 行（整个 m_pRtpRetrans 初始化 + setLossCallback lambda），替换为：

```cpp
    // 丢包恢复自闭环：RtpRetrans 内部决策 NACK→IDR，Kernel 只做传输
    m_pRtpRetrans.reset(new RtpRetrans());
    mediator->setRtpRetrans(m_pRtpRetrans.get());

    connect(m_pRtpRetrans.get(), &RtpRetrans::sig_sendNack,
            this, [this](unsigned int ssrc, unsigned short firstLost, unsigned short count) {
        if (!m_pTcpMediator || m_currentMeetingId == 0) return;
        _STRU_MEETING_NACK_RQ nack;
        nack.type = _DEF_MEETING_NACK_RQ;
        nack.meetingId = m_currentMeetingId;
        nack.ssrc = ssrc;
        nack.firstLostSeq = firstLost;
        nack.count = count;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&nack), sizeof(nack));
        TRACE("NACK_SEND ssrc=%u firstLost=%u count=%u", ssrc, firstLost, count);
    });

    connect(m_pRtpRetrans.get(), &RtpRetrans::sig_requestKeyFrame,
            this, [this](unsigned int ssrc) {
        auto it = m_ssrcToUserId.find(ssrc);
        if (it == m_ssrcToUserId.end() || !m_pTcpMediator) return;
        int videoSource = (ssrc == m_remoteScreenSsrc) ? 1 : 0;
        _STRU_MEETING_IDR_REQUEST req;
        req.type = _DEF_MEETING_IDR_REQUEST;
        req.meetingId = m_currentMeetingId;
        req.targetUserId = it->second;
        req.videoSource = videoSource;
        m_pTcpMediator->sendData(reinterpret_cast<const char*>(&req), sizeof(req));
        TRACE("IDR_REQUEST ssrc=%u videoSource=%d targetUserId=%d",
              ssrc, videoSource, it->second);
    });
```

- [ ] **Step 4: kernel.cpp — registerRemoteSsrc 中记录远端屏幕 SSRC**

在 `registerRemoteSsrc` 函数（第 259 行）中，第 267 行 `m_ssrcToUserId[ssrcScreen] = userId;` 之后追加：

```cpp
    m_remoteScreenSsrc = ssrcScreen;  // 供 IDR 请求时判断 videoSource
```

- [ ] **Step 5: 删除 m_pRtpRetrans 的 setMediator 调用**

在 `initRtcp` 中原第 199 行：
```cpp
    m_pRtpRetrans->setMediator(m_pUdpMediator.get());
```
这一行需要删除，因为新版 RtpRetrans 不再依赖 Mediator（通过信号通信）。

---

### Task 5: 编译验证 + 端到端测试

**文件:** 无代码改动

- [ ] **Step 1: 编译客户端**

```bash
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
mingw32-make clean -f Makefile.Release
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release -j4
```

预期：零 error。可能的 warning：未使用参数的 warning（与现有项目风格一致，可忽略）。

- [ ] **Step 2: 启动服务端 + 双客户端**

确认 `WeMeetClient.exe` 生成后：
1. 确认 VM 服务端运行中
2. 启动客户端 A（账号 11111111111）
3. 启动客户端 B（账号 22222222222）

- [ ] **Step 3: 端到端验证清单**

| # | 测试项 | 预期 |
|---|--------|------|
| 1 | A 入会 + B 入会 | 正常 |
| 2 | A 开摄像头 → B 看到画面 | 清晰流畅 |
| 3 | A 开屏幕共享 → B 看到画面 | **不卡顿** ← 核心验证 |
| 4 | 检查 trace 日志 | 应出现 `NACK_SEND` 和（如有连续丢包）`IDR_REQUEST` |
| 5 | A 关屏幕共享 → B 正常恢复 | 无残留 |

- [ ] **Step 4: Trace 日志验证**

检查 B 端 trace（`C:\temp\wemeet_trace_<PID>.log`）：
```bash
grep "NACK_SEND\|IDR_REQUEST" /c/temp/wemeet_trace_*.log
```

预期：
- `NACK_SEND` 出现（证明 NACK 已接入）
- `IDR_REQUEST` 仅在持续丢包时出现（不应频繁出现）
- 不再有旧的 `LOSS_IDR`（这个 trace 已被删除）

---

### Task 6: 提交

- [ ] **Step 1: 提交代码**

```bash
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
git add Net/rtp_retrans.h Net/rtp_retrans.cpp \
        Mediator/udp_client_mediator.h Mediator/udp_client_mediator.cpp \
        kernel.h kernel.cpp \
        docs/superpowers/specs/2026-06-26-loss-recovery-self-contained-design.md \
        docs/superpowers/plans/2026-06-26-loss-recovery-self-contained.md
git commit -m "[refactor] RtpRetrans自闭环丢包恢复：NACK重传→IDR升级状态机，对齐WebRTC NackModule"
```

---

### 自审

**1. Spec 覆盖:**
- onPacketReceived 替代 checkLoss+callback ✅ Task 2, 3
- NACK 状态机 (retries≥3→IDR) ✅ Task 2
- sig_sendNack + sig_requestKeyFrame 信号 ✅ Task 1
- m_remoteScreenSsrc 记录 ✅ Task 4 Step 4
- videoSource 仅针对丢包流 ✅ Task 4 Step 3 (lambda 中用 m_remoteScreenSsrc 判断)
- 删 LossCallback ✅ Task 3
- 删 sendNack ✅ Task 4 Step 2

**2. Placeholder scan:** 无 TBD/TODO。所有代码完整。

**3. 类型一致性:**
- signals: `sig_sendNack(unsigned int, unsigned short, unsigned short)` ↔ Kernel lambda 参数一致
- signals: `sig_requestKeyFrame(unsigned int)` ↔ Kernel lambda 参数一致
- `MAX_NACK_RETRIES = 3` 在头文件和 cpp 中使用一致
