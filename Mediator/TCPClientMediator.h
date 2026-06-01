#pragma once
#include"INetMediator.h"

class TCPClient;

class TCPClientMediator : public INetMediator {
    Q_OBJECT
public:
    TCPClientMediator();
    ~TCPClientMediator();
    //打开网络
    bool openNet() override;
    //关闭网络
    void closeNet() override;
    //发送数据（信令直发，TCP 阻塞 send）
    bool sendData(char* data, int len, long to) override;
    //转发数据
    void transmitData(char* data, int len, long from) override;

private:
};
