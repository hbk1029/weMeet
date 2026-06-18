# RTP/UDP 音视频流迁移 实施计划

> **For agentic workers:** 使用 superpowers:subagent-driven-development 按任务逐步实施。步骤使用 checkbox (`- [ ]`) 跟踪。

**目标：** 将音视频流从 TCP 迁移到 UDP/RTP，保持信令在 TCP，实现 SFU 转发模型

**架构：** 自研 RTP 12 字节头 + FU-A 分片；客户端新增 UdpClient/UdpClientMediator/RtpPacketer 三个类；服务端新增 UdpRelay；Kernel 同时持有 TCP + UDP 两套 INetMediator

**技术栈：** C++11, Qt 5.15.2 MinGW 32bit, WinSock2 UDP, RFC 3550/6184

**预估：** 新增 ~450 行，修改 ~200 行，删除 ~200 行

---

## 任务依赖图

```
Task 1 (RtpPacketer)     Task 3 (def.h 协议扩展)
       │                        │
       └──────┬─────────────────┘
              │
    Task 2 (UdpClient)
              │
    Task 4 (UdpClientMediator)
              │
    Task 5 (kernel.h/cpp 核心改动)
              │
    Task 6 (meetingdialog 改动)
              │
    Task 7 (.pro 文件更新)
              │
    ┌─────────┴─────────┐
    │                   │
Task 8 (服务端UdpRelay) Task 9 (服务端Kernel)
    │                   │
    └─────────┬─────────┘
              │
    Task 10 (编译验证)
```

## 并行策略

- Task 1 和 Task 3 可并行（无依赖）
- Task 8 和 Task 9 可并行（服务端独立）
- Task 1-7（客户端）和 Task 8-9（服务端）可并行

---

### Task 1: 新建 RtpPacketer（纯工具类，零依赖）

**文件：**
- 创建: `Net/rtp_packeter.h`
- 创建: `Net/rtp_packeter.cpp`

- [ ] **Step 1: 编写 rtp_packeter.h**

```cpp
#ifndef RTP_PACKETER_H
#define RTP_PACKETER_H

#include <cstdint>
#include <QByteArray>
#include <map>

// Payload Type 定义
enum RtpPT : uint8_t {
    PT_OPUS   = 96,
    PT_H264   = 97,
    PT_SCREEN = 98
};

// 一个 RTP 包（解包后返回）
struct RtpPacket {
    uint32_t ssrc;
    uint8_t  pt;
    uint16_t seq;
    uint32_t timestamp;
    bool     marker;
    QByteArray payload;
};

// RTP 封包/解包 + FU-A 分片/重组（纯静态方法 + 接收端缓冲状态）
class RtpPacketer
{
public:
    // === 封包（发送端调用）===
    // 输入：编码后的 payload + 元数据
    // 输出：1个或多个 RTP 包（H.264 > MTU 时 FU-A 分片为多包）
    // 返回 QList，每项为一个完整的 RTP 包（12B头 + 负载）
    static QList<QByteArray> pack(
        const uint8_t* payload, int payloadLen,
        uint32_t ssrc, uint8_t pt,
        uint16_t& seq, uint32_t timestamp,
        uint16_t mtu = 1400);

    // === 解包（接收端调用）===
    // 输入：原始 UDP 数据
    // 输出：若为完整帧则返回有效 RtpPacket，否则返回空（等后续分片）
    // FU-A 分片按 SSRC 内部缓冲，收齐后一次性返回完整帧
    RtpPacket unpack(const uint8_t* data, int len);

    // 清理指定 SSRC 的分片缓冲（远端退出时调用）
    void cleanSsrc(uint32_t ssrc);

private:
    // FU-A 分片缓冲
    struct FuABuffer {
        QList<QByteArray> fragments;
        uint16_t startSeq = 0;
        int totalExpected = 0;
    };
    std::map<uint32_t, FuABuffer> m_fuABuffers;

    // 写 RTP 12 字节头到 buffer
    static void writeRtpHeader(uint8_t* buf, uint8_t pt, bool marker,
                               uint16_t seq, uint32_t timestamp, uint32_t ssrc);
    // 读 RTP 头
    static void readRtpHeader(const uint8_t* buf, uint8_t& pt, bool& marker,
                              uint16_t& seq, uint32_t& timestamp, uint32_t& ssrc);

    static constexpr int RTP_HEADER_SIZE = 12;
    static constexpr uint8_t FU_INDICATOR = 0x1C;  // F=0,NRI=1,Type=28(FU-A)
};

#endif // RTP_PACKETER_H
```

- [ ] **Step 2: 编写 rtp_packeter.cpp 核心实现**

```cpp
#include "rtp_packeter.h"
#include <cstring>

static constexpr int RTP_HDR = 12;
static constexpr uint8_t FU_A_TYPE = 28;

// ─── 内部辅助：写 RTP 头 ───
void RtpPacketer::writeRtpHeader(uint8_t* buf, uint8_t pt, bool marker,
                                  uint16_t seq, uint32_t timestamp, uint32_t ssrc)
{
    buf[0] = 0x80 | (marker ? 0x01 : 0x00);          // V=2,P=0,X=0,CC=0
    buf[1] = pt & 0x7F;
    buf[2] = (seq >> 8) & 0xFF;
    buf[3] = seq & 0xFF;
    buf[4] = (timestamp >> 24) & 0xFF;
    buf[5] = (timestamp >> 16) & 0xFF;
    buf[6] = (timestamp >> 8) & 0xFF;
    buf[7] = timestamp & 0xFF;
    buf[8]  = (ssrc >> 24) & 0xFF;
    buf[9]  = (ssrc >> 16) & 0xFF;
    buf[10] = (ssrc >> 8) & 0xFF;
    buf[11] = ssrc & 0xFF;
}

// ─── 内部辅助：读 RTP 头 ───
void RtpPacketer::readRtpHeader(const uint8_t* buf, uint8_t& pt, bool& marker,
                                 uint16_t& seq, uint32_t& timestamp, uint32_t& ssrc)
{
    marker    = (buf[0] & 0x01) != 0;
    pt        = buf[1] & 0x7F;
    seq       = (static_cast<uint16_t>(buf[2]) << 8) | buf[3];
    timestamp = (static_cast<uint32_t>(buf[4]) << 24)
              | (static_cast<uint32_t>(buf[5]) << 16)
              | (static_cast<uint32_t>(buf[6]) << 8)
              | buf[7];
    ssrc      = (static_cast<uint32_t>(buf[8]) << 24)
              | (static_cast<uint32_t>(buf[9]) << 16)
              | (static_cast<uint32_t>(buf[10]) << 8)
              | buf[11];
}

// ─── 封包：自动处理 FU-A 分片 ───
QList<QByteArray> RtpPacketer::pack(
    const uint8_t* payload, int payloadLen,
    uint32_t ssrc, uint8_t pt,
    uint16_t& seq, uint32_t timestamp,
    uint16_t mtu)
{
    QList<QByteArray> packets;
    if (!payload || payloadLen <= 0) return packets;

    // Opus 音频或小 H.264 帧：单包
    if (pt == PT_OPUS || payloadLen <= (int)(mtu - RTP_HDR - 2)) {
        QByteArray pkt(RTP_HDR + payloadLen, Qt::Uninitialized);
        writeRtpHeader(reinterpret_cast<uint8_t*>(pkt.data()),
                       pt, true, seq++, timestamp, ssrc);
        memcpy(pkt.data() + RTP_HDR, payload, payloadLen);
        packets.append(pkt);
        return packets;
    }

    // H.264 FU-A 分片
    uint8_t naluHeader = payload[0];            // 原始 NALU 头
    uint8_t fuIndicator = 0x1C | (naluHeader & 0x60);  // FU-A type=28, 保留 NRI
    const uint8_t* naluData = payload + 1;       // 跳过 NALU 头（FU-A 中不重复）
    int naluDataLen = payloadLen - 1;
    int maxFuPayload = mtu - RTP_HDR - 2;        // 每片最大 NALU 数据量

    bool first = true;
    while (naluDataLen > 0) {
        int chunk = qMin(naluDataLen, maxFuPayload);
        bool last = (chunk == naluDataLen);

        QByteArray pkt(RTP_HDR + 2 + chunk, Qt::Uninitialized);
        uint8_t* buf = reinterpret_cast<uint8_t*>(pkt.data());
        writeRtpHeader(buf, pt, last, seq++, timestamp, ssrc);

        // FU indicator
        buf[RTP_HDR] = fuIndicator;
        // FU header：S=第一片 E=最后一片
        buf[RTP_HDR + 1] = (first ? 0x80 : 0x00) | (last ? 0x40 : 0x00) | (naluHeader & 0x1F);

        memcpy(buf + RTP_HDR + 2, naluData, chunk);

        packets.append(pkt);
        naluData += chunk;
        naluDataLen -= chunk;
        first = false;
    }
    return packets;
}

// ─── 解包：FU-A 重组 ───
RtpPacket RtpPacketer::unpack(const uint8_t* data, int len)
{
    RtpPacket result;
    result.payload.clear();

    if (!data || len < RTP_HDR) return result;

    uint8_t pt; bool marker; uint16_t seq; uint32_t ts; uint32_t ssrc;
    readRtpHeader(data, pt, marker, seq, ts, ssrc);

    const uint8_t* pay = data + RTP_HDR;
    int payLen = len - RTP_HDR;

    // 单包 NALU（非 FU-A）
    if (payLen > 0 && (pay[0] & 0x1F) != FU_A_TYPE) {
        result.ssrc = ssrc;
        result.pt = pt;
        result.seq = seq;
        result.timestamp = ts;
        result.marker = marker;
        result.payload = QByteArray(reinterpret_cast<const char*>(pay), payLen);
        return result;
    }

    // FU-A 分片
    if (payLen < 2) return result;  // 不完整

    uint8_t sBit = pay[1] & 0x80;  // Start bit
    uint8_t eBit = pay[1] & 0x40;  // End bit
    uint8_t naluType = pay[1] & 0x1F;

    FuABuffer& buf = m_fuABuffers[ssrc];

    if (sBit) {
        // 新帧开始：清理旧缓冲
        buf.fragments.clear();
        buf.startSeq = seq;
        buf.totalExpected = 0;

        // 重建 NALU 头
        uint8_t reconstructedNalu = (pay[0] & 0x60) | naluType;
        QByteArray chunk(reinterpret_cast<const char*>(pay + 2), payLen - 2);
        buf.fragments.append(QByteArray(1, reconstructedNalu));
        buf.fragments.append(chunk);
    } else if (!buf.fragments.isEmpty()) {
        // 中间片或结束片
        QByteArray chunk(reinterpret_cast<const char*>(pay + 2), payLen - 2);
        buf.fragments.append(chunk);
    }

    if (eBit && !buf.fragments.isEmpty()) {
        // 最后一帧：拼接所有分片
        QByteArray full;
        for (const auto& f : buf.fragments)
            full.append(f);
        buf.fragments.clear();

        result.ssrc = ssrc;
        result.pt = pt;
        result.seq = seq;
        result.timestamp = ts;
        result.marker = marker;
        result.payload = full;
        return result;
    }

    return result;  // 还没收齐
}

// ─── 清理 SSRC 缓冲 ───
void RtpPacketer::cleanSsrc(uint32_t ssrc)
{
    m_fuABuffers.erase(ssrc);
}
```

- [ ] **Step 3: 提交**

```bash
git add Net/rtp_packeter.h Net/rtp_packeter.cpp
git commit -m "[feat] 新增 RtpPacketer：RTP 封包/解包 + H.264 FU-A 分片/重组"
```

---

### Task 2: 新建 UdpClient : INet

**文件：**
- 创建: `Net/udp_client.h`
- 创建: `Net/udp_client.cpp`

- [ ] **Step 1: 编写 udp_client.h**

```cpp
#ifndef UDP_CLIENT_H
#define UDP_CLIENT_H

#include "INet.h"
#include <QString>

// UDP 客户端：bind 本地随机端口，sendto/recvfrom 服务端 UDP 地址
class UdpClient : public INet
{
public:
    explicit UdpClient(INetMediator* mediator);

    // INet 接口
    bool initNet() override;
    bool sendData(char* data, int len, long to) override;
    void recvData() override;
    void uninitNet() override;

    // 设置服务端 UDP 地址
    void setServerAddr(const char* ip, unsigned short port);
    // 获取本地绑定端口号
    unsigned short localPort() const { return m_localPort; }

    static unsigned __stdcall RecvThread(void* arg);

private:
    sockaddr_in m_serverAddr;
    unsigned short m_localPort;
    QString m_serverIP;
    unsigned short m_serverPort;
};

#endif // UDP_CLIENT_H
```

- [ ] **Step 2: 编写 udp_client.cpp**

```cpp
#include "udp_client.h"
#include "../Mediator/INetMediator.h"
#include <iostream>
using namespace std;

UdpClient::UdpClient(INetMediator* mediator)
    : INet(), m_localPort(0), m_serverPort(0)
{
    m_INetMedia = mediator;
}

bool UdpClient::initNet()
{
    m_isRunning = 1;
    m_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_sock == INVALID_SOCKET) {
        cout << "UdpClient: socket error:" << WSAGetLastError() << endl;
        return false;
    }

    // 设置允许端口重用（同机多客户端）
    int reuse = 1;
    setsockopt(m_sock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    // 接收缓冲区 2MB
    int rcvBuf = 2 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, (char*)&rcvBuf, sizeof(rcvBuf));

    // 绑定随机端口
    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = 0;  // 系统分配
    localAddr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&localAddr, sizeof(localAddr)) == SOCKET_ERROR) {
        cout << "UdpClient: bind error:" << WSAGetLastError() << endl;
        closesocket(m_sock);
        return false;
    }

    // 取得实际端口号
    int addrLen = sizeof(localAddr);
    getsockname(m_sock, (sockaddr*)&localAddr, &addrLen);
    m_localPort = ntohs(localAddr.sin_port);
    cout << "UdpClient: bound to port " << m_localPort << endl;

    // 启动接收线程
    m_hand = (HANDLE)_beginthreadex(nullptr, 0, &RecvThread, this, 0, nullptr);
    m_isRunning = 1;
    return true;
}

void UdpClient::setServerAddr(const char* ip, unsigned short port)
{
    m_serverIP = ip;
    m_serverPort = port;
    memset(&m_serverAddr, 0, sizeof(m_serverAddr));
    m_serverAddr.sin_family = AF_INET;
    m_serverAddr.sin_port = htons(port);
    m_serverAddr.sin_addr.s_addr = inet_addr(ip);
}

bool UdpClient::sendData(char* data, int len, long to)
{
    Q_UNUSED(to);
    if (!data || len <= 0 || m_sock == INVALID_SOCKET) return false;
    int ret = sendto(m_sock, data, len, 0,
                     (sockaddr*)&m_serverAddr, sizeof(m_serverAddr));
    return ret != SOCKET_ERROR;
}

void UdpClient::recvData()
{
    char buf[65536];
    while (m_isRunning) {
        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int ret = recvfrom(m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (ret == SOCKET_ERROR) {
            if (m_isRunning)
                cout << "UdpClient: recvfrom error:" << WSAGetLastError() << endl;
            break;
        }
        if (m_INetMedia && ret > 0) {
            m_INetMedia->transmitData(buf, ret, 0);
        }
    }
}

void UdpClient::uninitNet()
{
    m_isRunning = 0;
    if (m_hand) {
        if (WAIT_TIMEOUT == WaitForSingleObject(m_hand, 500)) {
            TerminateThread(m_hand, -1);
        }
        CloseHandle(m_hand);
        m_hand = nullptr;
    }
    if (m_sock != INVALID_SOCKET) {
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
    }
}

unsigned __stdcall UdpClient::RecvThread(void* arg)
{
    ((UdpClient*)arg)->recvData();
    return 0;
}
```

- [ ] **Step 3: 提交**

```bash
git add Net/udp_client.h Net/udp_client.cpp
git commit -m "[feat] 新增 UdpClient : INet，UDP socket 绑定/收发"
```

---

### Task 3: 协议扩展 — JOIN_NOTIFY 新增 SSRC 字段

**文件：**
- 修改: `Net/def.h` (客户端)
- 修改: `WeMeetServer/Net/def.h` (服务端，同步)

- [ ] **Step 1: 修改客户端 Net/def.h — 扩展 JOIN_RQ、JOIN_NOTIFY 和 MEMBER_INFO**

**扩展 _STRU_MEETING_JOIN_RQ**（客户端加入时携带 UDP 信息给服务端）：

```cpp
typedef struct _STRU_MEETING_JOIN_RQ {
    packType type;
    int userId;
    char userName[_DEF_MAX_LENGTH];
    int meetingId;
    // === 新增 ===
    uint16_t udpPort;
    uint32_t ssrcAudio;
    uint32_t ssrcCamera;
    uint32_t ssrcScreen;
    // ============
    _STRU_MEETING_JOIN_RQ() : type(_DEF_MEETING_JOIN_RQ), userId(0), meetingId(0),
        udpPort(0), ssrcAudio(0), ssrcCamera(0), ssrcScreen(0) {
        memset(userName, 0, _DEF_MAX_LENGTH);
    }
}_STRU_MEETING_JOIN_RQ;
```

**扩展 _STRU_MEETING_JOIN_NOTIFY**（服务端广播新成员的 UDP 信息给其他人）：

```cpp
    int isCreator;
    // === 新增 ===
    uint16_t udpPort;       // 客户端绑定的 UDP 端口
    uint32_t ssrcAudio;     // 音频流 SSRC
    uint32_t ssrcCamera;    // 摄像头流 SSRC
    uint32_t ssrcScreen;    // 屏幕共享流 SSRC
    // ============
    _STRU_MEETING_JOIN_NOTIFY() : type(_DEF_MEETING_JOIN_NOTIFY), meetingId(0), userId(0),
        isCreator(0), udpPort(0), ssrcAudio(0), ssrcCamera(0), ssrcScreen(0) {
```

同样扩展 `_STRU_MEETING_MEMBER_INFO`，在 `isCreator` 后新增相同 4 字段。

- [ ] **Step 2: 同步服务端 Net/def.h**

精确复制客户端 def.h 中 `_STRU_MEETING_JOIN_NOTIFY` 和 `_STRU_MEETING_MEMBER_INFO` 的新定义。

- [ ] **Step 3: 提交**

```bash
git add Net/def.h WeMeetServer/Net/def.h
git commit -m "[feat] 协议扩展：JOIN_NOTIFY/MEMBER_INFO 新增 udpPort + 3个SSRC字段"
```

---

### Task 4: 新建 UdpClientMediator : INetMediator

**文件：**
- 创建: `Mediator/udp_client_mediator.h`
- 创建: `Mediator/udp_client_mediator.cpp`

- [ ] **Step 1: 编写 udp_client_mediator.h**

```cpp
#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "INetMediator.h"
#include "../Net/rtp_packeter.h"
#include <map>

// 远端 RTP 流回调
typedef std::function<void(uint32_t ssrc, const QByteArray& payload)> RtpCallback;

class UdpClient;

class UdpClientMediator : public INetMediator
{
    Q_OBJECT
public:
    explicit UdpClientMediator();
    ~UdpClientMediator();

    // INetMediator 接口
    bool openNet() override;
    void closeNet() override;
    bool sendData(char* data, int len, long to) override;
    void transmitData(char* data, int len, long from) override;

    // UDP 端口 & 服务端地址
    unsigned short localPort() const;
    void setServerAddr(const char* ip, unsigned short port);

    // RTP 回调注册：按 SSRC 路由接收到的流
    // 每个 SSRC 注册一对回调：(音频回调, 视频回调)，pt 字段自动路由
    void registerSsrc(uint32_t ssrc, RtpCallback audioCb, RtpCallback videoCb);
    void unregisterSsrc(uint32_t ssrc);

    // 获取 RtpPacketer（供 kernel 发送时调用 pack）
    RtpPacketer* packeter() { return &m_packeter; }

signals:
    // 收到 RTCP SR 包时通知（为后续自适应预留）
    void sig_rtcpReceived();

private:
    UdpClient* m_pUdpClient;
    RtpPacketer m_packeter;

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    std::map<uint32_t, SsrcHandlers> m_ssrcMap;
};

#endif // UDP_CLIENT_MEDIATOR_H
```

- [ ] **Step 2: 编写 udp_client_mediator.cpp 核心逻辑**

```cpp
#include "udp_client_mediator.h"
#include "../Net/udp_client.h"
#include <QDebug>

UdpClientMediator::UdpClientMediator()
{
    m_INet = new UdpClient(this);
    m_pUdpClient = static_cast<UdpClient*>(m_INet);
}

UdpClientMediator::~UdpClientMediator() { closeNet(); }

unsigned short UdpClientMediator::localPort() const {
    return m_pUdpClient ? m_pUdpClient->localPort() : 0;
}

void UdpClientMediator::setServerAddr(const char* ip, unsigned short port) {
    if (m_pUdpClient) m_pUdpClient->setServerAddr(ip, port);
}

bool UdpClientMediator::openNet() {
    return m_INet->initNet();
}

void UdpClientMediator::closeNet() {
    m_INet->uninitNet();
}

// 发送 RTP 包（UDP sendto，非阻塞）
bool UdpClientMediator::sendData(char* data, int len, long to) {
    return m_INet->sendData(data, len, to);
}

// 收到原始 UDP 数据：RTP 解包 → PT 路由到回调
void UdpClientMediator::transmitData(char* data, int len, long from) {
    Q_UNUSED(from);
    RtpPacket pkt = m_packeter.unpack(reinterpret_cast<const uint8_t*>(data), len);
    if (pkt.payload.isEmpty()) return;

    auto it = m_ssrcMap.find(pkt.ssrc);
    if (it == m_ssrcMap.end()) return;

    if (pkt.pt == PT_OPUS && it->second.onAudio) {
        it->second.onAudio(pkt.ssrc, pkt.payload);
    } else if ((pkt.pt == PT_H264 || pkt.pt == PT_SCREEN) && it->second.onVideo) {
        it->second.onVideo(pkt.ssrc, pkt.payload);
    }
}

void UdpClientMediator::registerSsrc(uint32_t ssrc, RtpCallback audioCb, RtpCallback videoCb) {
    m_ssrcMap[ssrc] = {audioCb, videoCb};
}

void UdpClientMediator::unregisterSsrc(uint32_t ssrc) {
    m_ssrcMap.erase(ssrc);
    m_packeter.cleanSsrc(ssrc);
}
```

- [ ] **Step 3: 提交**

```bash
git add Mediator/udp_client_mediator.h Mediator/udp_client_mediator.cpp
git commit -m "[feat] 新增 UdpClientMediator : INetMediator，RTP 解包路由"
```

---

### Task 5: Kernel 核心改动 — 双 Mediator + RTP 发送/接收

**文件：**
- 修改: `kernel.h`
- 修改: `kernel.cpp`

- [ ] **Step 1: 修改 kernel.h — 新增成员和声明**

在 `kernel.h` 中添加：

```cpp
// 在 #include 区域添加
#include "./Mediator/udp_client_mediator.h"

// 在 private 区域，m_pMediator 旁边添加
    INetMediator* m_pUdpMediator;  // UdpClientMediator — RTP 媒体

    // 本地 SSRC（加入会议时随机生成）
    uint32_t m_ssrcAudio;
    uint32_t m_ssrcCamera;
    uint32_t m_ssrcScreen;

    // 本地 UDP 端口
    unsigned short m_udpLocalPort;

    // 远端 SSRC 路由表: ssrc → userId
    std::map<uint32_t, int> m_ssrcToUserId;

    // 生成 30 位随机 SSRC
    uint32_t generateSsrc();
```

- [ ] **Step 2: 修改 kernel.cpp 构造函数 — 初始化 UDP Mediator**

```cpp
// 在 Kernel::Kernel 构造函数中，m_pMediator = new TCPClientMediator; 之后添加：
    m_pUdpMediator = new UdpClientMediator;
    m_ssrcAudio = generateSsrc();
    m_ssrcCamera = generateSsrc();
    m_ssrcScreen = generateSsrc();
    m_udpLocalPort = 0;
```

同时在初始化列表中：
```cpp
// 在 m_myId(0), m_name() 后添加：
    , m_pUdpMediator(nullptr)
    , m_ssrcAudio(0), m_ssrcCamera(0), m_ssrcScreen(0)
    , m_udpLocalPort(0)
```

- [ ] **Step 3: 修改 kernel.cpp — generateSsrc 实现**

```cpp
uint32_t Kernel::generateSsrc() {
    // 生成 30 位随机数（避免使用 rand()，用系统时间+Qt 随机）
    qsrand(static_cast<uint>(QTime::currentTime().msecsSinceStartOfDay())
           + reinterpret_cast<uintptr_t>(this));
    return (static_cast<uint32_t>(qrand()) << 15) | (qrand() & 0x7FFF);
}
```

- [ ] **Step 4: 修改 slot_meetingCreate — 启动 UDP 并通告 SSRC**

```cpp
void Kernel::slot_meetingCreate() {
    // ... 原有逻辑不变 ...

    // 启动 UDP 传输
    if (!m_pUdpMediator) return;
    static_cast<UdpClientMediator*>(m_pUdpMediator)
        ->setServerAddr(_DEF_SERVER_IP, 8081);
    if (!m_pUdpMediator->openNet()) {
        // UDP 启动失败不阻塞（可降级到纯TCP）
        qDebug() << "[Kernel] UDP openNet failed, will use TCP only";
        return;
    }
    m_udpLocalPort = static_cast<UdpClientMediator*>(m_pUdpMediator)->localPort();
}
```

- [ ] **Step 5: 修改 slot_meetingAudio/slot_meetingVideo — 改用 RTP 发送**

将 `slot_meetingAudio` 和 `slot_meetingVideo` 中的 TCP 协议包构造替换为 RTP 封包：

```cpp
void Kernel::slot_meetingAudio(const char* data, int len) {
    if (m_currentMeetingId == 0 || !data || len <= 0) return;
    if (!m_pUdpMediator) return;

    auto* udpMediator = static_cast<UdpClientMediator*>(m_pUdpMediator);
    // 如果 UDP 未初始化（降级场景），跳过
    if (udpMediator->localPort() == 0) {
        // 回退：走 TCP（保留旧代码路径作为降级）
        /* --- 旧代码 --- */
        _STRU_MEETING_AUDIO_RQ rq;
        rq.userId = m_myId;
        rq.meetingId = m_currentMeetingId;
        rq.dataLen = len;
        memcpy(rq.data, data, len);
        int sendLen = (int)(sizeof(rq) - sizeof(rq.data) + len);
        m_pMediator->sendData((char*)&rq, sendLen, 0);
        return;
    }

    m_audioSendCount++;
    static uint16_t audioSeq = 0;
    static uint32_t audioTs = 0;
    audioTs += 960;  // 20ms @ 48000Hz

    QList<QByteArray> pkts = udpMediator->packeter()->pack(
        reinterpret_cast<const uint8_t*>(data), len,
        m_ssrcAudio, PT_OPUS,
        audioSeq, audioTs);

    for (const auto& pkt : pkts) {
        udpMediator->sendData(
            const_cast<char*>(pkt.constData()), pkt.size(), 0);
    }
}
```

`slot_meetingVideo` 同理，将 `_STRU_MEETING_VIDEO_RQ` 替换为 RTP 封包，SSRC 根据 `videoSource` 选择 `m_ssrcCamera` 或 `m_ssrcScreen`，PT 分别为 `PT_H264` 和 `PT_SCREEN`。

- [ ] **Step 6: 修改 dealMeetingJoinNotify — 从 JOIN_NOTIFY 提取 SSRC 并注册接收回调**

```cpp
void Kernel::dealMeetingJoinNotify(char* data, int len, long from) {
    Q_UNUSED(len); Q_UNUSED(from);
    _STRU_MEETING_JOIN_NOTIFY* notify = (_STRU_MEETING_JOIN_NOTIFY*)data;

    // ... 原有 UI 逻辑不变 ...

    // 注册远端 SSRC 路由（音频回调）
    if (m_pUdpMediator && m_pMeetingDlg) {
        auto* udpMediator = static_cast<UdpClientMediator*>(m_pUdpMediator);

        // 映射 SSRC → userId
        if (notify->ssrcAudio)  m_ssrcToUserId[notify->ssrcAudio]  = notify->userId;
        if (notify->ssrcCamera) m_ssrcToUserId[notify->ssrcCamera] = notify->userId;
        if (notify->ssrcScreen) m_ssrcToUserId[notify->ssrcScreen] = notify->userId;

        // 音频回调：PCM → AudioWrite
        if (notify->ssrcAudio && m_pMeetingDlg->getAudioWrite()) {
            auto audioCb = [this](uint32_t /*ssrc*/, const QByteArray& payload) {
                if (m_pMeetingDlg && m_pMeetingDlg->getAudioWrite()) {
                    m_pMeetingDlg->getAudioWrite()->slot_net_rx(
                        payload.constData(), payload.size());
                }
            };
            udpMediator->registerSsrc(notify->ssrcAudio, audioCb, nullptr);
        }

        // 视频回调：H.264 NALU → VideoDecoder
        auto makeVideoCb = [this](VideoDecoder* decoder) -> RtpCallback {
            return [this, decoder](uint32_t /*ssrc*/, const QByteArray& payload) {
                if (decoder) {
                    QByteArray pkt(payload);
                    QMetaObject::invokeMethod(decoder, "slot_decodePacket",
                        Qt::QueuedConnection, Q_ARG(QByteArray, pkt));
                }
            };
        };
        if (notify->ssrcCamera)
            udpMediator->registerSsrc(notify->ssrcCamera, nullptr,
                makeVideoCb(m_pMeetingDlg->getVideoDecoder()));
        if (notify->ssrcScreen)
            udpMediator->registerSsrc(notify->ssrcScreen, nullptr,
                makeVideoCb(m_pMeetingDlg->getVideoDecoderScreen()));
    }
}
```

- [ ] **Step 7: 修改 dealMeetingExitNotify — 清理 SSRC 路由**

```cpp
// 在 dealMeetingExitNotify 的 removeMember 之后添加：
    if (m_pUdpMediator) {
        auto* udpMediator = static_cast<UdpClientMediator*>(m_pUdpMediator);
        for (auto it = m_ssrcToUserId.begin(); it != m_ssrcToUserId.end(); ) {
            if (it->second == notify->userId) {
                udpMediator->unregisterSsrc(it->first);
                it = m_ssrcToUserId.erase(it);
            } else {
                ++it;
            }
        }
    }
```

- [ ] **Step 8: 修改 doLogoutCleanup — 关闭 UDP Mediator**

```cpp
// 在现有 m_pMediator->closeNet() 之前添加：
    if (m_pUdpMediator) {
        m_pUdpMediator->closeNet();
    }
```

- [ ] **Step 9: 提交**

```bash
git add kernel.h kernel.cpp
git commit -m "[feat] Kernel 双 Mediator：UDP RTP 发送/接收 + SSRC 路由管理"
```

---

### Task 6: MeetingDialog 改动 — 信令中携带 UDP 端口和 SSRC

**文件：**
- 修改: `meetingdialog.h`
- 修改: `meetingdialog.cpp`

- [ ] **Step 1: 修改 meetingdialog.h — 添加远端 SSRC 映射成员**

```cpp
    // 远端 SSRC 映射
    std::map<int, uint32_t> m_mapUserIdToSsrcCamera;  // userId → 摄像头 SSRC
    std::map<int, uint32_t> m_mapUserIdToSsrcScreen;  // userId → 屏幕 SSRC

    // 请求 IDR（通过 RTP — 暂时用信令触发，后续可改为 RTCP PLI）
    void requestKeyFrameBySsrc(uint32_t ssrc);
```

---

### Task 7: .pro 文件更新 — 添加新文件 + 删除旧文件

**文件：**
- 修改: `WeMeetClient.pro`

- [ ] **Step 1: 修改 WeMeetClient.pro**

在 SOURCES 中：
- 添加: `Net/rtp_packeter.cpp`, `Net/udp_client.cpp`, `Mediator/udp_client_mediator.cpp`
- 删除: `Net/network_send_worker.cpp`

在 HEADERS 中：
- 添加: `Net/rtp_packeter.h`, `Net/udp_client.h`, `Mediator/udp_client_mediator.h`
- 删除: `Net/network_send_worker.h`

- [ ] **Step 2: 删除 network_send_worker 文件**

```bash
git rm Net/network_send_worker.h Net/network_send_worker.cpp
```

- [ ] **Step 3: 提交**

```bash
git add WeMeetClient.pro
git commit -m "[refactor] 替换 SendThread 为 UdpClient/UdpClientMediator/RtpPacketer"
```

---

### Task 8: 服务端 UdpRelay（SSRC 路由表 + 转发）

**文件：**
- 创建: `WeMeetServer/Net/udp_relay.h`
- 创建: `WeMeetServer/Net/udp_relay.cpp`

- [ ] **Step 1: 编写 udp_relay.h**

```cpp
#ifndef UDP_RELAY_H
#define UDP_RELAY_H

#include <map>
#include <vector>
#include <mutex>
#include <atomic>
#include <netinet/in.h>
#include <pthread.h>

// SSRC 条目
struct SsrcEntry {
    uint32_t ssrc;
    int userId;
    int meetingId;
    int streamType;  // 0=Audio, 1=Camera, 2=Screen
    sockaddr_in clientAddr;
};

// UDP 包转发器
class UdpRelay
{
public:
    UdpRelay();
    ~UdpRelay();

    bool start(unsigned short port);
    void stop();

    // 注册/注销 SSRC（由 TCP 信令处理线程调用，线程安全）
    void addSsrc(const SsrcEntry& entry);
    void removeSsrc(uint32_t ssrc);
    void removeUserFromMeeting(int userId, int meetingId);
    void clearMeeting(int meetingId);

    // 添加会议成员地址（用于转发目标）
    void addMemberAddr(int userId, int meetingId, const sockaddr_in& addr);

    static void* relayThread(void* arg);

private:
    int m_sock;
    std::atomic<bool> m_running;
    pthread_t m_thread;

    std::mutex m_mutex;
    std::map<uint32_t, SsrcEntry> m_ssrcTable;
    // meetingId → [(userId, sockaddr_in)]
    std::map<int, std::vector<std::pair<int, sockaddr_in>>> m_meetingAddrs;

    uint16_t m_port;
};

#endif // UDP_RELAY_H
```

- [ ] **Step 2: 编写 udp_relay.cpp 核心转发循环**

```cpp
#include "udp_relay.h"
#include <iostream>
#include <cstring>
#include <unistd.h>
using namespace std;

UdpRelay::UdpRelay() : m_sock(-1), m_running(false), m_thread(0), m_port(0) {}

UdpRelay::~UdpRelay() { stop(); }

bool UdpRelay::start(unsigned short port)
{
    m_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sock < 0) { perror("UdpRelay socket"); return false; }

    int rcvBuf = 2 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("UdpRelay bind");
        close(m_sock);
        return false;
    }

    m_port = port;
    m_running = true;
    pthread_create(&m_thread, nullptr, &UdpRelay::relayThread, this);
    cout << "UdpRelay: listening on port " << port << endl;
    return true;
}

void UdpRelay::stop()
{
    m_running = false;
    if (m_sock >= 0) {
        shutdown(m_sock, SHUT_RDWR);
        close(m_sock);
        m_sock = -1;
    }
    if (m_thread) {
        pthread_join(m_thread, nullptr);
        m_thread = 0;
    }
}

void* UdpRelay::relayThread(void* arg)
{
    auto* self = static_cast<UdpRelay*>(arg);
    char buf[65536];

    while (self->m_running) {
        sockaddr_in fromAddr{};
        socklen_t fromLen = sizeof(fromAddr);
        int len = recvfrom(self->m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (len < 12) continue;  // 不足 RTP 头

        // 读 SSRC（偏移 8..11）
        uint32_t ssrc = (static_cast<uint32_t>(buf[8] & 0xFF) << 24)
                      | (static_cast<uint32_t>(buf[9] & 0xFF) << 16)
                      | (static_cast<uint32_t>(buf[10] & 0xFF) << 8)
                      | (buf[11] & 0xFF);

        std::lock_guard<std::mutex> lock(self->m_mutex);

        auto it = self->m_ssrcTable.find(ssrc);
        if (it == self->m_ssrcTable.end()) continue;

        int meetingId = it->second.meetingId;
        int senderId = it->second.userId;

        // 首次收到此 SSRC → 学习客户端地址
        it->second.clientAddr = fromAddr;

        // 转发给会议内其他成员
        auto addrsIt = self->m_meetingAddrs.find(meetingId);
        if (addrsIt == self->m_meetingAddrs.end()) continue;

        for (const auto& member : addrsIt->second) {
            if (member.first == senderId) continue;
            sendto(self->m_sock, buf, len, 0,
                   (const sockaddr*)&member.second, sizeof(sockaddr_in));
        }
    }
    return nullptr;
}

// ─── 线程安全的表格操作 ───
void UdpRelay::addSsrc(const SsrcEntry& entry) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ssrcTable[entry.ssrc] = entry;
}

void UdpRelay::removeSsrc(uint32_t ssrc) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ssrcTable.erase(ssrc);
}

void UdpRelay::removeUserFromMeeting(int userId, int meetingId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.userId == userId && it->second.meetingId == meetingId)
            it = m_ssrcTable.erase(it);
        else
            ++it;
    }
    auto addrIt = m_meetingAddrs.find(meetingId);
    if (addrIt != m_meetingAddrs.end()) {
        auto& v = addrIt->second;
        v.erase(std::remove_if(v.begin(), v.end(),
            [userId](const auto& p) { return p.first == userId; }), v.end());
    }
}

void UdpRelay::clearMeeting(int meetingId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto it = m_ssrcTable.begin(); it != m_ssrcTable.end(); ) {
        if (it->second.meetingId == meetingId)
            it = m_ssrcTable.erase(it);
        else
            ++it;
    }
    m_meetingAddrs.erase(meetingId);
}

void UdpRelay::addMemberAddr(int userId, int meetingId, const sockaddr_in& addr) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& v = m_meetingAddrs[meetingId];
    for (auto& m : v) {
        if (m.first == userId) { m.second = addr; return; }
    }
    v.push_back({userId, addr});
}
```

- [ ] **Step 3: 提交**

```bash
git add WeMeetServer/Net/udp_relay.h WeMeetServer/Net/udp_relay.cpp
git commit -m "[feat] 服务端 UdpRelay：SSRC 路由表 + recvfrom→sendto 纯转发"
```

---

### Task 9: 服务端 Kernel 集成 UdpRelay

**文件：**
- 修改: `WeMeetServer/Kernel/Kernel.h`
- 修改: `WeMeetServer/Kernel/Kernel.cpp`

- [ ] **Step 1: 修改 Kernel.h — 添加 UdpRelay 成员**

```cpp
#include "../Net/udp_relay.h"

// 在 public 区域添加：
    UdpRelay* m_pUdpRelay;
```

- [ ] **Step 2: 修改 Kernel.cpp — startServer 启动 UdpRelay**

在 `Kernel::startServer()` 中、`runServer()` 调用之前添加：
```cpp
    m_pUdpRelay = new UdpRelay;
    if (!m_pUdpRelay->start(8081)) {
        cerr << "Warning: UdpRelay failed to start on port 8081" << endl;
    }
```

- [ ] **Step 3: 修改 dealMeetingJoinRq — 提取 SSRC 并注册到 UdpRelay**

在 JOIN_NOTIFY 构造处（~750-756行），添加 SSRC 字段赋值：
```cpp
    notify.udpPort = rq->udpPort;       // 从 JOIN_RQ 扩展字段中读取
    notify.ssrcAudio = rq->ssrcAudio;
    notify.ssrcCamera = rq->ssrcCamera;
    notify.ssrcScreen = rq->ssrcScreen;
```

注意：`_STRU_MEETING_JOIN_RQ` 也需要同步扩展 udpPort/ssrc 字段。在客户端和服务端的 def.h 中同时修改。

并在 JOIN_NOTIFY 之后注册 SSRC：
```cpp
    if (m_pUdpRelay) {
        SsrcEntry audioEntry = {rq->ssrcAudio, rq->userId, rq->meetingId, 0, {}};
        m_pUdpRelay->addSsrc(audioEntry);
        if (rq->ssrcCamera) {
            SsrcEntry camEntry = {rq->ssrcCamera, rq->userId, rq->meetingId, 1, {}};
            m_pUdpRelay->addSsrc(camEntry);
        }
        if (rq->ssrcScreen) {
            SsrcEntry screenEntry = {rq->ssrcScreen, rq->userId, rq->meetingId, 2, {}};
            m_pUdpRelay->addSsrc(screenEntry);
        }
    }
```

- [ ] **Step 4: 修改 dealMeetingExitRq 和 handleDisconnect — 清理 SSRC**

在退出逻辑中添加 `m_pUdpRelay->removeUserFromMeeting(userId, meetingId);`

- [ ] **Step 5: 修改 dealMeetingEndRq — 批量清理**

添加 `m_pUdpRelay->clearMeeting(meetingId);`

- [ ] **Step 6: 提交**

```bash
git add WeMeetServer/Kernel/Kernel.h WeMeetServer/Kernel/Kernel.cpp
git commit -m "[feat] 服务端 Kernel 集成 UdpRelay：JOIN_NOTIFY SSRC注册 + 退出清理"
```

---

### Task 10: 编译验证 + 端到端检查

- [ ] **Step 1: 编译客户端**

```bash
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"
cd "D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release clean
mingw32-make -f Makefile.Release -j4
```

预期：编译成功，无错误

- [ ] **Step 2: 编译服务端**

```bash
ssh hbk@192.168.74.135 "cd ~/Desktop/QtSave/WeMeetServer && make clean && make"
```

预期：编译成功，无错误

- [ ] **Step 3: 端到端验证**

启动服务端 → 启动客户端 A → 启动客户端 B → 加入同一会议 → 验证音视频通信

- [ ] **Step 4: 提交（如有修复）**

```bash
git add -u && git commit -m "[fix] 编译修复 + 端到端调整"
```
