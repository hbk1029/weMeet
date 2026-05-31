#ifndef UDP_CLIENT_H
#define UDP_CLIENT_H

#include "INet.h"
#include <QString>

// UDP 客户端网络层：绑定随机端口，与服务器进行 UDP 收发
class UdpClient : public INet
{
public:
    explicit UdpClient(INetMediator* mediator);

    // ---- INet 接口 ----
    bool initNet() override;                        // 创建 UDP socket，绑定端口，启动接收线程
    bool sendData(char* data, int len, long to) override; // 向预设服务器地址发送数据
    void recvData() override;                       // 接收线程主循环
    void uninitNet() override;                      // 停止线程，关闭 socket

    // ---- UDP 专用 ----
    void setServerAddr(const char* ip, unsigned short port); // 设置服务器地址/端口
    unsigned short localPort() const { return m_localPort; }  // 返回绑定的本地端口

    // 接收线程入口
    static unsigned __stdcall RecvThread(void* arg);

private:
    sockaddr_in m_serverAddr;     // 服务端地址（sendto 目标）
    unsigned short m_localPort;   // bind 后由系统分配的本地端口
    QString m_serverIP;           // 服务端 IP 字符串（调试用）
    unsigned short m_serverPort;  // 服务端端口
};

#endif
