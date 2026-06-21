#include "TCPClientMediator.h"
#include "../Net/TCPClient.h"
#include "../Net/def.h"
#include <QDebug>

//打开网络
bool TCPClientMediator::openNet() {
    bool ok = m_INet->initNet();
    return ok;
}
//关闭网络
void TCPClientMediator::closeNet() {
    m_INet->uninitNet();
}

// 发送数据（信令直发，TCP 阻塞 send，信令包小无影响）
bool TCPClientMediator::sendData(const char* data, int len, long to) {
    Q_UNUSED(to);
    return m_INet->sendData(data, len, to);
}
//转发数据
void TCPClientMediator::transmitData(const char* data, int len, long from) {
    Q_EMIT sig_dealData(data, len, from);
}

TCPClientMediator::TCPClientMediator() {
    m_INet = std::make_unique<TCPClient>(this);
}

void TCPClientMediator::setServerAddr(const char* ip) {
    if (auto* tcp = dynamic_cast<TCPClient*>(m_INet.get())) {
        tcp->setServerAddr(ip);
    }
}
