#pragma once
#include <QByteArray>
#include <QObject>
#include <cstdint>
#include <map>
#include "common/protocol.h"

// RFC 3550 RTCP 接收报告（RR）收发与发送端 AIMD 码率自适应（运行于主线程）
class RtcpManager : public QObject
{
    Q_OBJECT
public:
    static constexpr int INTERVAL_MS = 3000;  // RR 汇报与码率调节周期（ms）

    explicit RtcpManager(QObject* parent = nullptr) : QObject(parent) {}

    // ---- 1. 会话配置（入会登记 / 退会清理）----
    void setReporterSsrc(uint32_t ssrc) { m_reporterSsrc = ssrc; }
    void addLocalStream(uint32_t ssrc, StreamType streamType, int maxBitrate);
    void removeRemoteStream(uint32_t ssrc);

    // ---- 2. 数据入口（由 RtpSession 在收包时调用）----
    void onRtpReceived(uint32_t ssrc, uint16_t seq, uint32_t rtpTimestamp,
                       uint32_t recvMs, uint8_t pt);
    void onRtcpReceived(const unsigned char* data, int len);

    // ---- 3. 周期触发（由 Kernel 每 3 秒调用）----
    void sendReceiverReports();  // 生产 RR（驱动服务端选层与对端 AIMD）
    void adjustBitrates();       // 消费本周期 RR 丢包反馈，执行 AIMD 调码率

signals:
    void sig_sendPacket(const QByteArray& packet);        // 交由 Kernel 经 UDP 发送 RR 包
    void sig_bitrateChanged(uint32_t ssrc, int bitrate);  // 交由 Kernel 调整对应编码器层码率

private:
    // 本地视频流 AIMD 状态
    struct LocalStream {
        StreamType type         = STREAM_CAMERA;
        int        bitrate      = 0;      // 当前码率（bps）
        int        maxBitrate   = 0;      // 本流升码率上限（bps）
        int        lowLossCount = 0;      // 连续低丢包周期数
        float      lossRate     = -1.0f;  // 本周期收到的最差丢包率，-1 表示无新 RR
    };

    // 远端拉流接收统计（用于生产 RR 的丢包率、最大序号与抖动）
    struct RemoteStream {
        uint32_t packetCount      = 0;    // 累计实收包数（0 表示首包未到）
        uint16_t baseSeq          = 0;    // 首包序号
        uint16_t maxSeq           = 0;    // 历史最大 16-bit 序号
        uint32_t seqCycles        = 0;    // 16-bit 序号回绕圈数
        uint32_t reportedExpected = 0;    // 上次发 RR 时的理论应收包数
        uint32_t reportedPackets  = 0;    // 上次发 RR 时的实收包数
        uint32_t rtpTimestamp     = 0;    // 上一包 RTP 时间戳
        uint32_t recvMs           = 0;    // 上一包到达时刻（ms）
        double   jitter           = 0.0;  // RFC 3550 到达间抖动（RTP 时钟单位）
    };

    QByteArray buildReceiverReport(uint32_t ssrc, const RemoteStream& s) const;

    uint32_t                         m_reporterSsrc = 0;
    std::map<uint32_t, LocalStream>  m_localStreams;
    std::map<uint32_t, RemoteStream> m_remoteStreams;
};
