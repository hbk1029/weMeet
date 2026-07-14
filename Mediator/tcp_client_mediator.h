#pragma once
#include"net_mediator.h"

class TCPClient;

class TCPClientMediator : public NetMediator {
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
    //TCP 连接意外断开通知
    void onDisconnected() override;
    //设置服务端 IP（覆盖 _DEF_SERVER_IP）
    void setServerAddr(const char* ip, unsigned short port) override;

signals:
    void sig_disconnected();
};
