#include "tcp_client_mediator.h"
#include "../network/tcp_client.h"
#include "../network/def.h"
#include <QDebug>

//打开网络
bool TCPClientMediator::openNet() {
    return m_pNet->initNet();
}
//关闭网络
void TCPClientMediator::closeNet() {
    m_pNet->uninitNet();
}

// 发送数据（信令直发，TCP 阻塞 send，信令包小无影响）
bool TCPClientMediator::sendData(const char* data, int len) {
    return m_pNet->sendData(data, len);
}
//转发数据
void TCPClientMediator::transmitData(const char* data, int len) {
    Q_EMIT sig_dealData(data, len);
}

void TCPClientMediator::onDisconnected() {
    Q_EMIT sig_disconnected();
}

TCPClientMediator::TCPClientMediator() {
    m_pNet = std::make_unique<TCPClient>(this);
}

void TCPClientMediator::setServerAddr(const char* ip, unsigned short port) {
    if (auto* tcp = static_cast<TCPClient*>( m_pNet.get())) {
        tcp->setServerAddr(ip, port);
    }
}
