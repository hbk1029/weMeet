#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "inet_mediator.h"
#include "../Net/rtp_packeter.h"
#include "../Net/byte_order.h"
#include <map>
#include <deque>
#include <functional>

// 远端RTP流回调：收到完整帧时调用
// captureMs: 发送端采集时间戳（ms），从 RTP ts + PT 时钟率反算，用于音视频同步
// seq: RTP 序列号，音频用于丢包检测+FEC恢复，视频暂不使用
typedef std::function<void(unsigned int ssrc, const QByteArray& payload, qint64 captureMs,
                      unsigned short seq)> RtpCallback;

class RtcpManager;
class RtpRetrans;

class UDPClientMediator : public INetMediator
{
    Q_OBJECT
public:
    explicit UDPClientMediator();
    ~UDPClientMediator();

    // INetMediator 接口
    bool openNet() override;
    void closeNet() override;
    bool sendData(const char* data, int len) override;
    void transmitData(const char* data, int len) override;

    // UDP 端口 & 服务端地址
    unsigned short localPort() const;
    void setServerAddr(const char* ip, unsigned short port) override;

    // RTP 回调注册：每个 SSRC 注册音频+视频回调，pt 字段自动路由
    void registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb);
    void unregisterSsrc(unsigned int ssrc);

    // RTCP 管理器（由 Kernel 注入）
    void setRtcpManager(RtcpManager* mgr) { m_pRtcpManager = mgr; }

    // NACK 丢包检测：lossDetected(ssrc, firstLost, count)
    using LossCallback = std::function<void(unsigned int ssrc, unsigned short firstLost, unsigned short count)>;
    void setLossCallback(LossCallback cb) { m_lossCallback = move(cb); }
    void setRtpRetrans(RtpRetrans* p) { m_pRtpRetrans = p; }

private:
    map<unsigned int, FuABuffer> m_fuABuffers;  // FU-A 分片重组缓冲（RtpPacketer::unpack 用）
    RtcpManager* m_pRtcpManager = nullptr;
    RtpRetrans* m_pRtpRetrans = nullptr;
    LossCallback m_lossCallback;
    int m_recvCount = 0;

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    std::map<unsigned int, SsrcHandlers> m_ssrcMap;

    struct PendingPacket {
        QByteArray payload;
        unsigned char pt;
        unsigned short seq;
        qint64 captureMs;
        unsigned int recvTimeMs;
    };
    std::map<unsigned int, std::deque<PendingPacket>> m_pendingPackets;
    static constexpr size_t kMaxPendingPerSsrc = 30;
    static constexpr size_t kMaxPendingTotal = 150;
    static constexpr unsigned int kPendingTimeoutMs = 3000;
    size_t m_pendingTotal = 0;

private slots:
    // 在主线程执行 RTP/RTCP 处理（收包线程只拷贝+排队，业务逻辑都在主线程）
    Q_INVOKABLE void processUdpPacket(QByteArray data, uint recvMs);
};

#endif
