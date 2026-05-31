#ifndef UDP_CLIENT_MEDIATOR_H
#define UDP_CLIENT_MEDIATOR_H

#include "INetMediator.h"
#include "../Net/rtp_packeter.h"
#include <map>
#include <functional>

// 远端 RTP 流回调：收到完整帧时调用
typedef std::function<void(unsigned int ssrc, const QByteArray& payload)> RtpCallback;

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

    // RTP 回调注册：每个 SSRC 注册音频+视频回调，pt 字段自动路由
    void registerSsrc(unsigned int ssrc, RtpCallback audioCb, RtpCallback videoCb);
    void unregisterSsrc(unsigned int ssrc);

    // 获取 RtpPacketer（供 kernel 发送时调用 pack）
    RtpPacketer* packeter() { return &m_packeter; }

private:
    UdpClient* m_pUdpClient;
    RtpPacketer m_packeter;

    struct SsrcHandlers {
        RtpCallback onAudio;
        RtpCallback onVideo;
    };
    std::map<unsigned int, SsrcHandlers> m_ssrcMap;
};

#endif
