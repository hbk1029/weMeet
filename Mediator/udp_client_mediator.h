#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "net_mediator.h"
#include "../network/rtp_packeter.h"
#include "../network/byte_order.h"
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

class UDPClientMediator : public NetMediator
{
    Q_OBJECT
public:
    explicit UDPClientMediator();
    ~UDPClientMediator();

    // 生命周期
    bool openNet() override;
    void closeNet() override;
    // 发送
    bool sendData(const char* data, int len) override;
    // 接收（收包线程回调）
    void transmitData(const char* data, int len) override;
    void onDisconnected() override {}  // UDP 无连接概念，空实现

    // 地址
    unsigned short localPort() const;
    void setServerAddr(const char* ip, unsigned short port) override;

    // SSRC 管理
    void registerSsrc(unsigned int ssrc, RtpCallback audioCallback, RtpCallback videoCallback);
    void removeSsrc(unsigned int ssrc);
    void clearSsrcs();

    // 依赖注入
    void setRtcpManager(RtcpManager* mgr) { m_pRtcpManager = mgr; }
    void setRtpRetrans(RtpRetrans* p) { m_pRtpRetrans = p; }

private:
    // 接收管线步骤
    Q_INVOKABLE void processPacket(QByteArray data, uint recvMs);
    void handleRtcp(const unsigned char* raw, int len, uint recvMs);
    void recordRecv(const RtpHeader& hdr, int len, uint recvMs);
    void checkLoss(const RtpHeader& hdr);
    void route(const RtpPacket& pkt, qint64 captureMs, uint recvMs);

    void popPending(unsigned int ssrc, const RtpCallback& audioCallback);
    void dropPending(unsigned int ssrc);
    void timeoutPending();
    void clearPending();

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    struct PendingPacket {
        QByteArray payload;
        unsigned char pt;
        unsigned short seq;
        qint64 captureMs;
        unsigned int recvTimeMs;
    };

    std::map<unsigned int, SsrcHandlers> m_ssrcMap;
    std::map<unsigned int, FuABuffer> m_fuABuffers;
    std::map<unsigned int, std::deque<PendingPacket>> m_pendingPackets;
    size_t m_pendingTotal = 0;
    RtcpManager* m_pRtcpManager = nullptr;
    RtpRetrans* m_pRtpRetrans = nullptr;
    int m_recvCount = 0;

    static constexpr size_t MAX_PENDING_PER_SSRC = 30;
    static constexpr size_t MAX_PENDING_TOTAL = 150;
    static constexpr unsigned int PENDING_TIMEOUT_MS = 3000;
};

#endif
