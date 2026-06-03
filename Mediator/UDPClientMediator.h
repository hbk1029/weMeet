#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "INetMediator.h"
#include "../Net/rtp_packeter.h"
#include <map>
#include <functional>

using namespace std;

// 远端 RTP 流回调：收到完整帧时调用
// captureMs: 发送端采集时间戳（ms），从 RTP ts + PT 时钟率反算，用于音视频同步
typedef function<void(unsigned int ssrc, const QByteArray& payload, qint64 captureMs)> RtpCallback;

class UDPClient;
class RtcpManager;

class UDPClientMediator : public INetMediator
{
    Q_OBJECT
public:
    explicit UDPClientMediator();
    ~UDPClientMediator();

    // INetMediator 接口
    bool openNet() override;
    void closeNet() override;
    bool sendData(char* data, int len, long to) override;
    void transmitData(char* data, int len, long from) override;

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

private:
    UDPClient* m_pUDPClient;
    RtpPacketer m_packeter;
    RtcpManager* m_pRtcpManager = nullptr;

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    map<unsigned int, SsrcHandlers> m_ssrcMap;

    // 从 RTP 原始包中提取 SSRC 和 RTP 时间戳（大端序，偏移 8/4）
    static unsigned int readRtpSsrc(const unsigned char* data, int len);
    static unsigned int readRtpTs(const unsigned char* data, int len);
    static unsigned short readRtpSeq(const unsigned char* data, int len);
    static unsigned char readRtpPt(const unsigned char* data, int len);
    static bool isRtcpPacket(const unsigned char* data, int len);
};

#endif
