#pragma once
#include <map>
#include <functional>
#include <QByteArray>
#include <QMutex>

class RtcpManager
{
public:
    // =========================================================================
    // RTCP 协议常量（RFC 3550）
    // =========================================================================

    static constexpr unsigned char PT_SR = 200;              // Sender Report
    static constexpr unsigned char PT_RR = 201;              // Receiver Report
    static constexpr int HEADER_MIN  = 8;                    // RTCP 头最小字节数
    static constexpr int SR_BYTES    = 28;                   // SR 包大小
    static constexpr int RR_BYTES    = 32;                   // RR 包大小（含 1 个 report block）
    static constexpr unsigned char VERSION = 2;              // RTCP 协议版本号

    // NTP epoch: 1900-01-01 比 Unix epoch 早 2208988800 秒
    static constexpr unsigned long long NTP_DELTA_SEC = 2208988800ULL;

    // RTP 序号是 16-bit，差值超过半个空间（32768）判定为回绕
    static constexpr unsigned short SEQ_WRAP_GAP = 32768;
    static constexpr unsigned int   SEQ_MODULUS  = 65536;

    static constexpr unsigned int CLOCK_AUDIO = 48000;
    static constexpr unsigned int CLOCK_VIDEO = 90000;

    // RFC 3550 抖动平滑公式：J_new = J_old + (|D| - J_old) / 16
    static constexpr int JITTER_ALPHA = 16;

    // DLSR 时间单位：1/65536 秒
    static constexpr unsigned int DLSR_SCALE = 65536;

    // RTCP 报告间隔：局域网环境 3 秒足够
    static constexpr int INTERVAL_MS = 3000;

    // =========================================================================
    // AIMD 码率自适应参数
    // =========================================================================

    static constexpr int   BITRATE_MIN         = 100000;    // 绝对下限 100kbps
    static constexpr int   BITRATE_MAX_CAMERA  = 7000000;   // v2 高清摄像头上限
    static constexpr int   BITRATE_MAX_SCREEN  = 6000000;   // v2 高清屏幕共享上限
    static constexpr int   BITRATE_STEP_CAMERA = 100000;    // 加性增加步长
    static constexpr int   BITRATE_STEP_SCREEN = 150000;
    static constexpr float LOSS_HI             = 0.05f;     // 丢包 > 5% 触发降码率
    static constexpr float LOSS_LO             = 0.02f;     // 丢包 < 2% 触发升码率
    static constexpr float DECREASE_FACTOR     = 0.80f;     // 乘性因子
    static constexpr int   HI_STREAK           = 1;         // 高丢包连续次数阈值
    static constexpr int   LO_STREAK           = 3;         // 低丢包连续次数阈值

    // =========================================================================
    // 类型定义
    // =========================================================================

    enum StreamType { STREAM_CAMERA = 0, STREAM_SCREEN = 1 };

    typedef std::function<void(const unsigned char*, int)> SendFunc;

    // 发送端统计（本地 SSRC → 对端反馈的丢包率 + AIMD 状态）
    struct SendStats {
        unsigned int packetCount      = 0;
        unsigned int byteCount        = 0;
        unsigned int lastRtpTimestamp = 0;
        int          streamType       = STREAM_CAMERA;
        int          currentBitrate   = 0;
        int          highLossStreak   = 0;       // 连续高丢包次数
        int          lowLossStreak    = 0;       // 连续低丢包次数
        float        lastLossRate     = -1.0f;   // -1 = 还没收到对端 RR
        unsigned int clockRate        = 0;       // RR jitter 的 RTP 时钟频率
        double       lastRemoteJitterMs = -1.0;  // -1 = RR 尚未提供
        double       lastRttMs        = -1.0;    // -1 = RR 中没有可用 LSR/DLSR
    };

    // 接收端统计（远端 SSRC → 本地收包质量）
    struct RecvStats {
        unsigned int  packetCount           = 0;
        unsigned int  byteCount             = 0;
        unsigned short maxSeq               = 0;
        unsigned short baseSeq              = 0;
        bool          baseSeqSet            = false;
        unsigned int  cycles                = 0;        // 序号回绕圈数
        unsigned int  lastExpected          = 0;        // 上次 RR 时的预期总包数
        unsigned int  lastReceived          = 0;        // 上次 RR 时的实收总包数
        unsigned int  lastRtpTimestamp      = 0;
        unsigned int  lastRecvTimeMs        = 0;
        unsigned int  jitter                = 0;        // RFC 3550 抖动（timestamp 单位）
        bool          hasReceivedFirstPacket = false;    // 是否已收到第一个包
        unsigned int  clockRate             = 0;        // 48000 或 90000
        unsigned int  lastSrNtpHigh         = 0;        // 最近 SR 的 NTP 秒（高 32 位）
        unsigned int  lastSrNtpLow          = 0;        // 最近 SR 的 NTP 小数（低 32 位）
        unsigned int  lastSrRecvMs          = 0;        // 收到该 SR 的本地时间
    };

    // 时钟映射：通过 SR 包中的 (NTP 绝对时间, RTP ts) 建立发送端→接收端时间转换
    struct ClockMap {
        qint64       senderNtpMs     = 0;
        qint64       senderRtpTs     = 0;
        qint64       receiverLocalMs = 0;
        unsigned int clockRate       = 0;
        bool         valid           = false;
    };

    struct BitrateDecision {
        unsigned int ssrc    = 0;
        int          bitrate = 0;    // 0 = 不需要调整
    };

    // 负值表示尚不可观测，调用方必须输出 null/missing，不能写成 0。
    struct QosSnapshot {
        double lossRate = -1.0;
        double jitterMs = -1.0;
        double rttMs = -1.0;
    };


    // =========================================================================
    // 公有接口
    // =========================================================================

    RtcpManager()  = default;
    ~RtcpManager() = default;

    // 发送端：每次 sendto 之后调用，记录发送的包数和字节数
    void recordSent(unsigned int ssrc, int bytes, unsigned int rtpTimestamp);

    // 接收端：每次收到 RTP 包后调用，更新丢包/抖动统计
    void recordReceived(unsigned int ssrc, unsigned short seq, int bytes,
                        unsigned int rtpTimestamp, unsigned int recvMs, unsigned char pt);

    // 本地流的注册和注销
    void addLocalStream(unsigned int ssrc, int streamType, int bitrate);
    void removeLocalStream(unsigned int ssrc);

    // 远端流注销（对端退出会议时调用）
    void removeRemoteStream(unsigned int ssrc);

    // 定时发送 RTCP 报告：遍历所有本地流发 SR，遍历所有远端流发 RR
    void sendAllSenderReports(SendFunc send);
    void sendAllReceiverReports(unsigned int reporterSsrc, SendFunc send);

    // 处理收到的 RTCP 包（SR → 更新时钟映射，RR → 更新丢包率）
    bool processRtcpPacket(const unsigned char* data, int len, unsigned int recvMs);

    // 发送端 captureMs → 接收端本地时间（ms），返回 -1 表示尚无 SR 映射
    qint64 senderToReceiverMs(unsigned int ssrc, qint64 senderCaptureMs);

    // 发送端 captureMs → 发送端 NTP 时间轴（ms），用于绝对时间诊断或跨发送端
    // 对齐。同一发送端的音视频 captureMs 已共享单调时钟，应直接比较；不要用各
    // SR 的网络到达时刻替代，否则公网到达抖动会被误判为音画偏移。
    qint64 senderToTimelineMs(unsigned int ssrc, qint64 senderCaptureMs);

    // 查询接收抖动（ms），供视频抖动缓冲/音画同步使用
    int jitterMs(unsigned int ssrc) const;

    // 发送端读对端 RR，接收端读本地 RTP 统计。
    QosSnapshot qosSnapshot(unsigned int ssrc, bool sending) const;

    // AIMD 决策：根据丢包率返回一条码率调整建议，每次调用只返回一个流
    BitrateDecision tuneBitrate();

    // 编码器应用新码率后回调，更新内部基准值
    void updateBitrate(unsigned int ssrc, int bitrate);

private:
    // NTP 时间戳：高 32 位 = 秒（1900 年起算），低 32 位 = 小数（2^32 分之一）
    struct NtpTime { unsigned int high; unsigned int low; };

    static NtpTime     getCurrentNtp();        // 返回当前 NTP 时间
    static unsigned int steadyNowMs();         // 单调毫秒时钟（仅本地差值用）

    // 构建 RTCP 包（纯函数，不碰成员变量）
    static QByteArray buildSenderReport(unsigned int ssrc, unsigned int packetCount,
                                        unsigned int byteCount, unsigned int rtpTimestamp);
    static QByteArray buildReceiverReport(unsigned int reporterSsrc, unsigned int reporteeSsrc,
                                          unsigned char fracLost, unsigned int extMaxSeq,
                                          unsigned int jitter, unsigned int lsr, unsigned int dlsr);

    // RFC 3550 丢包统计
    static unsigned int calcExpected(const RecvStats& r);
    static unsigned char calcFractionLost(const RecvStats& r);

    // AIMD 流类型 → 参数查表
    static int maxBitrateFor(int streamType);
    static int stepFor(int streamType);

    // ---- 核心数据（QMutex 保护）----
    std::map<unsigned int, SendStats> m_senders;      // 本地 SSRC → 发送统计
    std::map<unsigned int, RecvStats> m_receivers;    // 远端 SSRC → 接收统计
    std::map<unsigned int, ClockMap>  m_clockMaps;    // 远端 SSRC → 时钟映射

    mutable QMutex m_mutex;
};
