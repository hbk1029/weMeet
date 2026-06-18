# 网络架构升级：TCP 信令 + RTP/UDP 音视频流

**日期：** 2026-05-31
**状态：** 设计完成，待评审

---

## 一、动机

当前所有数据（信令、音频 Opus、摄像头 H.264、屏幕共享 H.264）均通过单一 TCP 连接传输，存在问题：

- **队头阻塞**：屏幕共享 I 帧（可达 400KB）阻塞后续音频和信令包
- **TCP 重传**：丢失包强制重传，实时音视频无法跳过已过时的帧
- **无 QoS 反馈**：发送端不知道网络状况，无法自适应调整

## 二、设计目标

- 信令保留在 TCP（可靠性优先），音视频迁移到 UDP/RTP（实时性优先）
- 服务端 SFU 模型：纯转发不编解码，CPU 开销极低
- 复用现有 `INet`/`INetMediator` 抽象接口，Kernel 同时持有 TCP + UDP 两套传输
- 自研 RTP（12字节固定头），不引入 WebRTC 等重量级依赖
- 多方会议兼容（10 人+），每端上行 1 路流，服务端转发 N-1 路

## 三、协议栈

```
┌──────────────────────────────────────────┐
│  Opus 音频帧  │  H.264 NALU (摄像头/屏幕) │  ← 负载
├──────────────────────────────────────────┤
│          RTP 12 字节固定头                 │  ← RtpPacketer
├──────────────────────────────────────────┤
│          UDP socket (sendto/recvfrom)     │  ← UdpClient : INet
└──────────────────────────────────────────┘
```

### 3.1 RTP 固定头（RFC 3550 子集）

```
 0  1  2  3  4  5  6  7  8  9 10 11
┌──┬──┬──┬──┬──┬──┬──┬──┬──┬──┬──┬──┐
│V=2│P│X│CC=0│ M │    PT     │   Sequence #   │
├──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┴──┤
│            Timestamp (32-bit)          │
├──────────────────┬────────────────────┤
│   SSRC (32-bit)  │    Payload ...     │
└──────────────────┴────────────────────┘
```

| 字段 | 大小 | 说明 |
|------|------|------|
| V | 2 bit | 版本号，固定 2 |
| P | 1 bit | 填充，固定 0 |
| X | 1 bit | 扩展头，固定 0 |
| CC | 4 bit | CSRC 计数，固定 0 |
| M | 1 bit | Marker：帧结束标志 |
| PT | 7 bit | Payload Type |
| Sequence # | 16 bit | 每包 +1，用于丢包检测 |
| Timestamp | 32 bit | 采样时钟 |
| SSRC | 32 bit | 流标识，随机生成 + 冲突检测 |

### 3.2 Payload Type 定义

| PT | 流类型 | 编码 | 时钟频率 | 典型包大小 |
|----|--------|------|----------|-----------|
| 96 | 音频 | Opus | 48000 Hz | ~100 B |
| 97 | 摄像头 | H.264 | 90000 Hz | ~2-30 KB（FU-A 分片） |
| 98 | 屏幕共享 | H.264 | 90000 Hz | ~50-400 KB（FU-A 分片） |

### 3.3 H.264 FU-A 分片（RFC 6184）

MTU = 1400 字节。小于 MTU 的 NALU 单包发送，大于 MTU 的拆为 FU-A 分片：

```
分片 START: RTP头 │ FU indicator │ FU header(S=1,E=0) │ NALU payload[0..1398]
分片 MID:   RTP头 │ FU indicator │ FU header(S=0,E=0) │ NALU payload[1399..2797]
分片 END:   RTP头 │ FU indicator │ FU header(S=0,E=1) │ NALU payload[2798..N]   M=1
```

规则：
- 所有分片共用同一 RTP Timestamp，序号递增
- 最后一个分片 M=1
- 丢任一分片 → 整帧丢弃，等下一个 IDR 恢复
- 音频 Opus 不做分片（单帧 ~100B，远小于 MTU）

## 四、信令扩展

### 4.1 JOIN_NOTIFY 扩展

在现有 `_STRU_MEETING_JOIN_NOTIFY` 结构体中增加 RTP 路由信息：

```cpp
typedef struct _STRU_MEETING_JOIN_NOTIFY {
    packType type;
    int meetingId;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int isCreator;
    // === 新增字段 ===
    uint16_t udpPort;     // 客户端绑定的 UDP 端口
    uint32_t ssrcAudio;   // 音频流 SSRC
    uint32_t ssrcCamera;  // 摄像头流 SSRC
    uint32_t ssrcScreen;  // 屏幕共享流 SSRC
    // ================
} _STRU_MEETING_JOIN_NOTIFY;
```

### 4.2 RTP 会话生命周期

```
A 加入会议 → JOIN_RQ → 服务端
  ← JOIN_RS（含现有成员 SSRC 列表）

服务端 → JOIN_NOTIFY 广播给 B,C,D（含 A 的 SSRC + UDP 端口）
B,C,D → 用 A 的 SSRC 建立收流路由 → 开始接收 A 的 RTP 包

A 开关摄像头/麦克风 → 不发/恢复发包即可，无需信令
  对端超时检测（5秒无包）→ 判定流已停止

A 退出会议 → EXIT_RQ(TCP) → 服务端
  服务端 → 清理 SSRC 表 → EXIT_NOTIFY 广播
  其他成员 → 清理 A 的 SSRC → 停止接收
```

### 4.3 SSRC 路由表（服务端）

```cpp
struct SsrcEntry {
    uint32_t ssrc;
    int userId;
    int meetingId;
    int streamType;  // 0=Audio, 1=Camera, 2=Screen
    sockaddr_in clientAddr;  // 客户端 UDP 地址（首次 recvfrom 学习）
};
std::map<uint32_t, SsrcEntry> m_ssrcTable;
```

## 五、组件架构

### 5.1 新增类

| 类 | 父类 | 职责 | 预估行数 |
|----|------|------|---------|
| `UdpClient` | `INet` | UDP socket 管理：bind/sendto/recvfrom 循环 | ~80 行 |
| `UdpClientMediator` | `INetMediator` | 管理 UdpClient，收发中转，RTP 路由到回调 | ~100 行 |
| `RtpPacketer` | 无（纯工具类） | RTP 封包/解包 + FU-A 分片/重组 | ~120 行 |

### 5.2 修改的文件

| 文件 | 改动 |
|------|------|
| `Net/INet.h` | 无需改动 |
| `Mediator/INetMediator.h` | 无需改动 |
| `Net/def.h`（客户端） | JOIN_NOTIFY/MEMBER_INFO 新增 4 字段 |
| `WeMeetServer/Net/def.h` | 同步客户端 |
| `kernel.h` | 新增 `m_pUdpMediator` 成员 + SSRC 成员 + RTP 回调声明 |
| `kernel.cpp` | `slot_meetingAudio/Video` 改用 RTP 发送，JOIN_NOTIFY 扩展，RTP 接收回调注册 |
| `meetingdialog.h/.cpp` | 音频/视频数据走 UDP Mediator 发送 |
| `WeMeetClient.pro` | 添加 `udp_client`/`udp_client_mediator`/`rtp_packeter` |
| `WeMeetServer/Kernel/Kernel.h` | 新增 `UdpRelay*` 成员 |
| `WeMeetServer/Kernel/Kernel.cpp` | JOIN_NOTIFY 提取 SSRC 建路由，EXIT_NOTIFY 清理，END_MEETING 批量清理 |
| `WeMeetServer/WeMeetServer.pro` | 添加 `udp_relay` |

### 5.3 可删除的文件

| 文件 | 原因 |
|------|------|
| `Net/network_send_worker.h` | UDP sendto 不阻塞，不需要异步发送线程 + 优先级队列 |
| `Net/network_send_worker.cpp` | 同上 |

### 5.4 服务端新增类

| 类 | 职责 | 预估行数 |
|----|------|---------|
| `UdpRelay` | SSRC 路由表 + recvfrom → sendto 转发循环 | ~150 行 |

### 5.5 UdpRelay 转发逻辑

```cpp
void UdpRelay::run() {
    while (m_running) {
        char buf[65536];
        sockaddr_in fromAddr;
        recvfrom(m_sock, buf, sizeof(buf), &fromAddr);

        // 读 RTP 头获取 SSRC
        uint32_t ssrc = readSsrc(buf);
        auto it = m_ssrcTable.find(ssrc);
        if (it == m_ssrcTable.end()) continue;  // 未知 SSRC，丢弃

        int meetingId = it->second.meetingId;
        int senderId = it->second.userId;

        // 转发给会议内所有其他成员
        for (auto& member : m_meetingMembers[meetingId]) {
            if (member.userId == senderId) continue;
            sendto(m_sock, buf, len, 0, &member.addr);
        }
    }
}
```

## 六、线程模型

```
主线程                              UdpClient 收包线程
──────                              ─────────────────
MeetingDialog                       while(m_isRunning)
  Kernel::slot_meetingAudio           recvfrom() 阻塞等待
    → RtpPacketer::pack()             → transmitData()
    → UdpClientMediator::sendData()     → RtpPacketer::unpack()
      → sendto() (非阻塞，立即返回)        → 按 SSRC 路由到对应回调
                                           → emit sig_remoteAudio/Camera/Screen
Kernel::slot_meetingVideo (同上)
```

**关键简化：** UDP `sendto()` 不阻塞，无需之前的 `SendThread` + 双优先级队列。整个 `network_send_worker.h/.cpp` 可以删除。

**Kernel 持有两套 Mediator：**

```cpp
INetMediator* m_pTcpMediator;  // TCPClientMediator — 信令
INetMediator* m_pUdpMediator;  // UdpClientMediator  — RTP 媒体
```

接口完全一致，Kernel 调用方式不变：信令走 TCP，媒体走 UDP。

## 七、RtpPacketer 调用位置

### 发送路径（kernel.cpp）

```
编码器输出 → kernel.cpp:
  slot_meetingAudio(data, len)
    → RtpPacketer::pack(data, len, ssrcAudio, PT_OPUS, seq++, ts)
    → m_pUdpMediator->sendData(pkt)

  slot_meetingVideo(data, videoSource)
    → RtpPacketer::pack(data, len, ssrc, PT_H264, seq++, ts)
      内部：>1400B → FU-A 分片为 N 个 RTP 包
    → 每个分片 → m_pUdpMediator->sendData(pkt)
```

### 接收路径（UdpClientMediator）

```
recvfrom() → UdpClient::recvData()
  → UdpClientMediator::transmitData(raw, len, from)
    → RtpPacketer::unpack(raw, len)
      单包：返回完整 payload
      FU-A：按 SSRC 缓冲，收齐后返回完整帧
    → 按 SSRC 路由 → callback → 解码器
```

## 八、服务端端口分配

- TCP 8080：信令（不变）
- UDP 8081：所有 RTP/RTCP 流（服务端单端口，靠 SSRC 区分流）

客户端随机绑定本地 UDP 端口，在 JOIN_RQ 时通过 TCP 信令告知服务端。

## 九、SSRC 管理

- 客户端加入会议时随机生成 3 个 SSRC（Audio/Camera/Screen）
- SSRC 通过 JOIN_NOTIFY 信道广播给所有参会者
- 收到远端 JOIN_NOTIFY 时，建立 `SSRC → userId → (AudioWrite/VideoDecoder)` 路由
- 收到 EXIT_NOTIFY 时，清理对应 SSRC 路由
- 关机/崩溃 → 服务端超时检测（心跳丢失 10s → 清理 SSRC + 广播 EXIT_NOTIFY）

## 十、RTCP 发送端报告（最小实现）

每 2 秒发送一次 RTCP SR 包（28 字节），发送到同一 UDP 端口，靠 PT 字段区分：

```
PT=200(SR)：
  SSRC │ NTP timestamp(8B) │ RTP timestamp(4B) │ packet count(4B) │ octet count(4B)
```

接收端统计丢包率和抖动，为后续自适应码率预留接口。不实现 RTCP RR（接收端报告），MVP 阶段不需要。

## 十一、变更量估算

| 类别 | 文件数 | 行数 |
|------|--------|------|
| 新增文件 | 4（客户端 3 + 服务端 1） | ~450 行 |
| 修改文件 | ~10 | ~200 行 |
| 删除文件 | 2（network_send_worker） | ~200 行 |
| **合计** | | **+450 / -200** |

## 十二、风险与缓解

| 风险 | 缓解 |
|------|------|
| UDP 丢包导致画面花屏 | FU-A 丢任一分片整帧丢弃，等下一个 IDR；Opus 自带 FEC |
| 客户端 UDP 端口被防火墙拦截 | 首次通信前做 UDP 连通性探测 |
| SSRC 冲突（随机碰撞概率 ~1/2^30） | 客户端检测冲突后重新随机 |
| 服务端单端口 UDP 缓冲区满 | SO_RCVBUF 设为 2MB，优先丢弃低优流 |
| 同机两个客户端端口冲突 | 客户端 bind 时 SO_REUSEADDR |

## 十三、不在范围内的功能

- NAT 穿透（STUN/TURN）— 当前内网环境不需要
- SRTP 加密 — 内网不需要，后续按需添加
- RTCP 自适应码率 — 预留统计接口，MVP 不实现自动调整
- RTP 重传（RTX）— Opus FEC + H.264 IDR 刷新已足够
- 音频冗余编码（RED）— 后续按需
