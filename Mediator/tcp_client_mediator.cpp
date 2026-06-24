#include "tcp_client_mediator.h"
#include "../Net/tcp_client.h"
#include "../Net/def.h"
#include <QDebug>

//打开网络
bool TCPClientMediator::openNet() {
    return m_INet->initNet();
}
//关闭网络
void TCPClientMediator::closeNet() {
    m_INet->uninitNet();
}

// 发送数据（信令直发，TCP 阻塞 send，信令包小无影响）
bool TCPClientMediator::sendData(const char* data, int len) {
    return m_INet->sendData(data, len);
}
//转发数据
void TCPClientMediator::transmitData(const char* data, int len) {
    Q_EMIT sig_dealData(data, len);
}

TCPClientMediator::TCPClientMediator() {
    m_INet = std::make_unique<TCPClient>(this);
}

void TCPClientMediator::setServerAddr(const char* ip, unsigned short port) {
    if (auto* tcp = static_cast<TCPClient*>( m_INet.get())) {
        tcp->setServerAddr(ip, port);
    }
}
