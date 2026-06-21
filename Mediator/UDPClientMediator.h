#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "INetMediator.h"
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

class UDPClient;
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
    bool sendData(const char* data, int len, long to) override;
    void transmitData(const char* data, int len, long from) override;

    // UDP 端口 & 服务端地址
    unsigned short localPort() const;
    void setServerAddr(const char* ip, unsigned short port);

    // RTP 回调注册：每个 SSRC 注册音频+视频回调，pt 字段自动路由
    void registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb);
    void unregisterSsrc(unsigned int ssrc);

    // 获取 RtpPacketer（供 kernel 发送时调用 pack）
    RtpPacketer* packeter() { return &m_packeter; }

    // RTCP 管理器（由 Kernel 注入）
    void setRtcpManager(RtcpManager* mgr) { m_pRtcpManager = mgr; }

    // NACK 丢包检测：lossDetected(ssrc, firstLost, count)
    using LossCallback = std::function<void(unsigned int ssrc, unsigned short firstLost, unsigned short count)>;
    void setLossCallback(LossCallback cb) { m_lossCallback = move(cb); }
    void setRtpRetrans(RtpRetrans* p) { m_pRtpRetrans = p; }

private:
    UDPClient* m_pUDPClient;
    RtpPacketer m_packeter;
    RtcpManager* m_pRtcpManager = nullptr;
    RtpRetrans* m_pRtpRetrans = nullptr;
    LossCallback m_lossCallback;
    int m_recvCount = 0;

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    std::map<unsigned int, SsrcHandlers> m_ssrcMap;

    // SSRC 注册竞态缓冲：B 加入时 UDP 包先于 TCP MEMBER_INFO 到达，暂存至 SSRC 注册后处理
    struct PendingPacket {
        QByteArray payload;
        unsigned char pt;
        unsigned short seq;
        qint64 captureMs;
        unsigned int recvTimeMs;  // 用于超时清理
    };
    std::map<unsigned int, std::deque<PendingPacket>> m_pendingPackets;
    static constexpr int kMaxPendingPerSsrc = 30;      // 每 SSRC 最多缓冲 30 个包
    static constexpr int kMaxPendingTotal = 150;        // 全 SSRC 总计上限
    static constexpr unsigned int kPendingTimeoutMs = 3000;  // 3 秒超时清理
    int m_pendingTotal = 0;                             // 当前缓冲总数

    // RTP 头字段提取（大端序偏移，使用 byte_utils.h）
    static unsigned int readRtpSsrc(const unsigned char* data, int len) {
        return len >= 12 ? readBE32(data + 8) : 0;
    }
    static unsigned int readRtpTs(const unsigned char* data, int len) {
        return len >= 8 ? readBE32(data + 4) : 0;
    }
    static unsigned short readRtpSeq(const unsigned char* data, int len) {
        return len >= 4 ? readBE16(data + 2) : 0;
    }
    static unsigned char readRtpPt(const unsigned char* data, int len) {
        return len >= 2 ? (data[1] & 0x7F) : 0;
    }
    static bool isRtcpPacket(const unsigned char* data, int len) {
        unsigned char pt = readRtpPt(data, len);
        return pt >= 200 && pt <= 204;
    }
};

#endif
