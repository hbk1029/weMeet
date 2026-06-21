#ifndef RTCP_MANAGER_H
#define RTCP_MANAGER_H

#include <map>
#include <functional>
#include <QByteArray>
using namespace std;

// RTCP Payload Type（与 RTP PT 96-98 区分，200-204 为 RTCP 固定范围）
#define PT_RTCP_SR      (200)
#define PT_RTCP_RR      (201)
#define RTCP_INTERVAL_MS (3000)    // RTCP 报告间隔 3 秒

// AIMD 参数
#define RTCP_ADAPT_MIN_BITRATE        (100000)   // 最低 100kbps
#define RTCP_ADAPT_MAX_CAMERA_BITRATE (6000000)  // 摄像头最高 6Mbps（初始 5Mbps）
#define RTCP_ADAPT_MAX_SCREEN_BITRATE (5000000)  // 屏幕共享最高 5Mbps（初始 4Mbps）
#define RTCP_ADAPT_CAMERA_STEP        (100000)   // 摄像头加性增加步长 100kbps
#define RTCP_ADAPT_SCREEN_STEP        (150000)   // 屏幕加性增加步长 150kbps
#define RTCP_ADAPT_LOSS_THRESHOLD_HI  (0.05f)    // 丢包率 >5% 触发乘性减少
#define RTCP_ADAPT_LOSS_THRESHOLD_LO  (0.02f)    // 丢包率 <2% 触发加性增加
#define RTCP_ADAPT_DECREASE_FACTOR    (0.8f)     // 乘性减少因子
#define RTCP_ADAPT_HI_CONSECUTIVE     (1)        // 立即响应高丢包
#define RTCP_ADAPT_LO_CONSECUTIVE     (3)        // 连续低丢包次数才触发上调

// 流类型（用于码率边界判断）
enum RtcpStreamType {
    RTCP_STREAM_CAMERA = 0,
    RTCP_STREAM_SCREEN = 1
};

// 发送统计（per 本地 SSRC）
struct RtcpSendStats {
    unsigned int  pktCount    = 0;   // 累计发送 RTP 包数
    unsigned int  octetCount  = 0;   // 累计发送字节数（RTP 头+载荷）
    unsigned int  lastRtpTs   = 0;   // 最近一次 RTP 时间戳
    int           streamType  = 0;   // STREAM_CAMERA / STREAM_SCREEN
    int           currentBitrate = 0; // 当前编码码率（bps）
    // AIMD 状态
    int  consecutiveHiLoss = 0;      // 连续高丢包计数
    int  consecutiveLoLoss = 0;      // 连续低丢包计数
    float lastLossRate      = -1.0f; // -1=尚未收到 RR 反馈，不进行 AIMD 调整
};

// 接收统计（per 远端 SSRC）
struct RtcpRecvStats {
    unsigned int  pktCount     = 0;   // 累计接收 RTP 包数
    unsigned int  octetCount   = 0;   // 累计接收字节数
    unsigned short maxSeq      = 0;   // 已收到最大序号
    unsigned short baseSeq     = 0;   // 初始序号（首个收到的包）
    bool     baseSeqSet        = false; // 是否已设置初始序号
    unsigned int  cycles       = 0;   // 序号回绕次数
    unsigned int  expectedPrior= 0;   // 上次报告时的期待包数
    unsigned int  receivedPrior= 0;   // 上次报告时的实收包数
    unsigned int  cumLost      = 0;   // 累计丢包数
    // 抖动计算（RFC 3550）
    unsigned int  lastRtpTs    = 0;   // 最近一次 RTP 时间戳
    unsigned int  lastRecvTime = 0;   // 最近一次本地接收时间（ms）
    unsigned int  jitter       = 0;   // 当前抖动（timestamp units）
    bool     firstPkt          = true; // 首个包标记
    unsigned int  clockRate    = 0;   // 时钟频率 48000(音频)/90000(视频)，从首个 RTP 包 PT 判定
    // LSR/DLSR
    unsigned int  lastSRNtpMsw = 0;   // 最近收到的 SR 的 NTP MSW
    unsigned int  lastSRNtpLsw = 0;   // 最近收到的 SR 的 NTP LSW
    unsigned int  lastSRRecvTime = 0; // 收到该 SR 的本地时间（ms）
};

// RTCP SR 时钟映射：将发送端 captureMs 转换为接收端本地时间
struct SenderClockMap {
    qint64 senderNtpMs = 0;      // 发送端 NTP 绝对时间（ms）
    qint64 senderRtpTs = 0;      // 发送端 RTP 时间戳（对应上述 NTP 时刻）
    qint64 receiverLocalMs = 0;  // 接收端本地单调时间（收到 SR 时）
    unsigned int clockRate = 0;  // 时钟频率：48000(音频) 或 90000(视频)
    bool valid = false;
};

// RTCP 发送回调：传 raw 字节由 Kernel 通过 UDPClientMediator 发出
typedef function<void(const unsigned char* data, int len)> RtcpSendFunc;

class RtcpManager
{
public:
    RtcpManager();
    ~RtcpManager();

    // ---- 发送端统计（发送 RTP 包后调用，rtpTs 用于 SR 报告）----
    void recordSent(unsigned int ssrc, int pktSize, unsigned int rtpTs);

    // ---- 接收端统计（收到 RTP 包后调用，pt 用于区分时钟频率）----
    void recordReceived(unsigned int ssrc, unsigned short seq, int pktSize,
                       unsigned int rtpTs, unsigned int recvTimeMs, unsigned char pt);

    // ---- 注册本地流（发送 SR 前必须调用）----
    void registerLocalStream(unsigned int ssrc, int streamType, int currentBitrate);

    // ---- 注销本地流 ----
    void unregisterLocalStream(unsigned int ssrc);

    // ---- 清除远端流统计（远端退出时调用）----
    void unregisterRemoteStream(unsigned int ssrc);

    // ---- 生成并发送 SR（遍历所有本地 SSRC）----
    void sendAllSR(RtcpSendFunc sendFunc);

    // ---- 生成并发送 RR（遍历所有远端 SSRC）----
    void sendAllRR(unsigned int reporterSsrc, RtcpSendFunc sendFunc);

    // ---- 处理收到的 RTCP 包 ----
    // 返回 true 表示该包是 RTCP 且已处理
    bool handleRtcp(const unsigned char* data, int len, unsigned int recvTimeMs);

    // ---- 时钟映射：发送端 captureMs → 接收端本地时间（ms）----
    // 通过 RTCP SR 的 (NTP 绝对时间, RTP ts) 映射建立转换
    // 返回 -1 表示该 SSRC 尚无有效 SR 映射
    qint64 senderToReceiverMs(unsigned int ssrc, qint64 senderCaptureMs);

    // ---- 接收抖动（ms），用于视频抖动缓冲 ----
    int jitterMs(unsigned int ssrc) const;

    // ---- AIMD 自适应决策 ----
    // 返回 (ssrc, recommendedBitrate) 对；仅在有变更时返回非零码率
    struct AdaptDecision {
        unsigned int ssrc;
        int  recommendedBitrate;  // 0=无需调整
    };
    AdaptDecision checkAdaptation(unsigned int remoteSsrc);

    // ---- 更新当前码率（编码器外部通知）----
    void updateLocalBitrate(unsigned int ssrc, int bitrate);

private:
    // 发送统计：本地 SSRC → stats
    map<unsigned int, RtcpSendStats> m_sendStats;

    // 接收统计：远端 SSRC → stats
    map<unsigned int, RtcpRecvStats> m_recvStats;

    // 时钟映射：远端 SSRC → 发送端→接收端 时间转换参数
    map<unsigned int, SenderClockMap> m_clockMaps;

    // NTP 时间戳（RTCP 协议用 64-bit NTP 格式）
    void getNtpTimestamp(unsigned int& msw, unsigned int& lsw);

    // 构建 SR 包（28 字节，不含 RTP 头——RTCP 自带 SSRC）
    QByteArray buildSR(unsigned int ssrc, unsigned int pktCount, unsigned int octetCount,
                       unsigned int rtpTs);

    // 构建 RR + 1 report block（32 字节）
    QByteArray buildRR(unsigned int reporterSsrc, unsigned int reporteeSsrc,
                       unsigned char fracLost, unsigned int cumLost,
                       unsigned int extMaxSeq, unsigned int jitter,
                       unsigned int lsr, unsigned int dlsr);

    // 序列号扩展（回绕处理）
    unsigned int extendSeq(unsigned short seq, unsigned short base, unsigned int cycles,
                          unsigned short& maxSeq, bool& baseSet);

    // 计算丢包率
    float calcLossRate(const RtcpRecvStats& stats);
    // AIMD 流类型 → 参数映射
    static int getMaxBitrate(int streamType);
    static int getIncreaseStep(int streamType);

    // 计算 fraction lost（8-bit 定点，对应 RR 的 fraction lost 字段）
    unsigned char calcFractionLost(const RtcpRecvStats& stats);

    // 计算 expected packets
    unsigned int expectedPackets(const RtcpRecvStats& stats);
};

#endif // RTCP_MANAGER_H
