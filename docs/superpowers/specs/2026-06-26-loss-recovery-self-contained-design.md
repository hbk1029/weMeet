# RtpRetrans 自闭环丢包恢复

## 目标

将丢包检测、NACK 重传、IDR 升级三层逻辑封装到 `RtpRetrans` 内部，对齐 WebRTC `NackModule` 的自主决策模式。外层（Kernel/UdpClientMediator）只负责传输，不参与丢包恢复策略。

## 当前问题

```
checkLoss() → 返回 LossRange → UdpClientMediator 调 m_lossCallback → Kernel lambda
    → 强行同时发 camera+screen 两条 IDR 请求（不管丢的是哪个流）
    → sendNack() 已实现但从未被调用
```

决策散落在 Kernel lambda 中，NACK 重传系统形同虚设。

## 设计方案

### RtpRetrans 改造

RtpRetrans 从纯数据容器升级为 **QObject + 自闭环决策模块**：

```
                          RtpRetrans（QObject）
                          ┌──────────────────────────────────────┐
UdpClientMediator         │                                      │           Kernel
  收包线程                 │  onPacketReceived(ssrc, seq)         │
     │                    │    ↓                                 │
     │  ── 每个 RTP 包 ──→│  checkLoss(ssrc, seq)                │
     │                    │    ↓ 检测到丢包                       │
     │                    │  构造 NACK 包                         │
     │                    │    ↓                                 │
     │                    │  sig_sendNack(ssrc,firstLost,count) →│ TCP 发 NACK
     │                    │    ↓ m_nackTracker[ssrc].retries++   │
     │                    │    ↓ 正常包到达 → retries=0（复位）    │
     │                    │    ↓ retries ≥ 3                      │
     │                    │  sig_requestKeyFrame(ssrc) ──────────→│ TCP 发 IDR
     │                    │                                      │
     │                    │  savePacket() / getPacket()          │
     │                    │  （无变化，继续服务 NACK 重传）        │
                          └──────────────────────────────────────┘
```

### 接口变化

```cpp
// ---- 头文件 ----
class RtpRetrans : public QObject
{
    Q_OBJECT
public:
    static constexpr int MAX_BUFFER_SIZE  = 256;
    static constexpr int MAX_NACK_RETRIES = 3;    // 新增：NACK 连续失败阈值

    struct LossRange { /* 不变 */ };

    // ---- 发送端（不变）----
    void savePacket(unsigned int ssrc, unsigned short seq, const QByteArray& rtpPacket);
    QByteArray getPacket(unsigned int ssrc, unsigned short seq);

    // ---- 接收端 ----
    // 改为 void，内部自闭环。替代旧的 checkLoss() + m_lossCallback
    void onPacketReceived(unsigned int ssrc, unsigned short seq);

    void cleanSsrc(unsigned int ssrc);

signals:
    // 向外层请求发送 NACK 包（_STRU_MEETING_NACK_RQ 已序列化，含 meetingId 占位）
    // Kernel 连接此信号 → 填 meetingId → TCP 发送
    void sig_sendNack(unsigned int ssrc, unsigned short firstLost, unsigned short count);

    // NACK 连续失败 3 次 → 升级请求 IDR
    void sig_requestKeyFrame(unsigned int ssrc);

private:
    void requestKeyFrame(unsigned int ssrc);   // 发出 sig_requestKeyFrame

    struct NackState {
        unsigned short firstLostSeq = 0;       // 首次检测到的丢包起始 seq
        unsigned short count        = 0;       // 丢包数量
        int           retries       = 0;       // 连续丢包次数
    };

    // ---- 现有成员（保留）----
    struct StoredPacket { /* 不变 */ };
    struct RingBuf { /* 不变 */ };
    struct ReceiverState {
        unsigned short lastSeq   = 0;
        bool           isStarted = false;
    };
    map<unsigned int, RingBuf>       m_senders;
    map<unsigned int, ReceiverState> m_receivers;
    mutable QMutex m_mutex;

    // ---- 新增成员 ----
    map<unsigned int, NackState> m_nackTracker;   // SSRC → NACK 重试状态
};
```

### 状态机

```
正常收包 (seq == lastSeq + 1)
    → m_nackTracker[ssrc].retries = 0（复位）
    → 无操作

正常收包 (seq > lastSeq + 1)   ← 检测到丢包
    → 构造 _STRU_MEETING_NACK_RQ
    → emit sig_sendNack(ssrc, firstLost, count)
    → m_nackTracker[ssrc] = {firstLost, count, retries+1}
    → retries >= 3 ?
        ├── 是 → emit sig_requestKeyFrame(ssrc)
        └── 否 → 等待重传补上

正常收包 (diff < 0, 不是回绕)  ← 乱序/晚到/重传
    → 不动 lastSeq（现有逻辑保留）
    → 无操作
```

### 外层改动

**UdpClientMediator::processPacket（简化）**
```cpp
// 旧：LossRange range = m_pRtpRetrans->checkLoss(ssrc, seq);
//     if (range.lossCount > 0) m_lossCallback(ssrc, ...);
// 新：单行调用，无需判断
m_pRtpRetrans->onPacketReceived(hdr.ssrc, hdr.seq);
```

**Kernel::initRtcpManager（删 ~20 行，加 ~8 行连接）**
```cpp
// 删掉：setLossCallback lambda（15 行）
// 删掉：sendNack() 独立函数（NACK 构造移入 RtpRetrans）
// 新增：两个信号连接
connect(m_pRtpRetrans.get(), &RtpRetrans::sig_sendNack,
        this, [this](unsigned int ssrc, unsigned short firstLost, unsigned short count) {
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

**Kernel 新增成员：`m_remoteScreenSsrc`**
- 在 `dealMeetingMemberInfo` 中注册远端 SSRC 时记录屏幕共享 SSRC，供 IDR 请求时判断 videoSource
- 初始化为 0，`dealMeetingMemberInfo` 中赋值：`m_remoteScreenSsrc = info.ssrcScreen;`
- 值为 0 时（无屏幕共享），`videoSource` 默认 = 0（摄像头），行为正确

### 改动清单

| 文件 | 改动 | 净变化 |
|------|------|--------|
| `Net/rtp_retrans.h` | +QObject 继承，+NackState，+3 方法，+2 signals | +25 行 |
| `Net/rtp_retrans.cpp` | +onPacketReceived 实现，+NACK 重试状态机 | +40 行 |
| `Mediator/udp_client_mediator.h` | 删除 m_lossCallback / setLossCallback | -5 行 |
| `Mediator/udp_client_mediator.cpp` | checkLoss+callback 改为 onPacketReceived 单行调用 | -3 行 |
| `kernel.h` | +m_remoteScreenSsrc，-sendNack 声明，RtpRetrans → unique_ptr | +2 / -2 行 |
| `kernel.cpp` | 删 lossCallback lambda + sendNack 实现，加 2 个 connect | -20 / +15 行 |
| `WeMeetClient.pro` | 无变化（文件名不变） | 0 |
| **服务端** | **无变化** | 0 |

### 不变的部分

- `savePacket` / `getPacket`：继续服务 NACK 重传
- `checkLoss`：逻辑完全不变，只是从 public 改为 private，由 `onPacketReceived` 内部调用
- `cleanSsrc`：退出会议时清理，同时清理 `m_nackTracker`
- 服务端 NACK 转发、IDR 转发：完全不动
- 协议定义：完全不动
