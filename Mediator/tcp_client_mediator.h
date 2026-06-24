#pragma once
#include"inet_mediator.h"

class TCPClient;

class TCPClientMediator : public INetMediator {
    Q_OBJECT
public:
    TCPClientMediator();
    //打开网络
    bool openNet() override;
    //关闭网络
    void closeNet() override;
    //发送数据（信令直发，TCP 阻塞 send）
    bool sendData(const char* data, int len) override;
    //转发数据
    void transmitData(const char* data, int len) override;
    //设置服务端 IP（覆盖 _DEF_SERVER_IP）
    void setServerAddr(const char* ip, unsigned short port) override;
};
