#include "tcp_client.h"
#include <QDebug>
#include <QNetworkProxy>
#include <cstring>

static constexpr int MAX_PACKET_SIZE = 64 * 1024 * 1024;  // 64MB 包体上限（防 DoS）

// 构造：以 parent 管理 QTcpSocket 生命周期，连接信号
TcpClient::TcpClient(QObject* parent)
    : QObject(parent)
{
    m_socket = new QTcpSocket(this);
    m_socket->setProxy(QNetworkProxy::NoProxy);  // 绕过系统代理直连信令服务

    connect(m_socket, &QTcpSocket::readyRead,
            this, &TcpClient::onReadyRead);
    connect(m_socket, &QTcpSocket::disconnected,
            this, &TcpClient::slot_disconnected);
}

TcpClient::~TcpClient() {
    // 析构前断开所有信号，防止 stop 触发 sig_disconnected → Kernel 重连
    disconnect(m_socket, nullptr, this, nullptr);
    stop();
}

// 启动网络：连接服务端，重置缓冲区状态
bool TcpClient::start() {
    m_recvBuf.clear();
    m_expectedLen = 0;
    m_socket->connectToHost(m_serverIP, m_serverPort);
    return m_socket->waitForConnected(5000);
}

// 停止网络：断开连接
void TcpClient::stop() {
    if (m_socket->state() == QAbstractSocket::ConnectedState && m_socket->bytesToWrite() > 0) {
        m_socket->flush();
    }
    m_socket->disconnectFromHost();
    m_recvBuf.clear();
    m_expectedLen = 0;
}

// 发送数据：4B 原生字节序长度头 + 数据体，循环写防止部分写入
bool TcpClient::sendData(const char* data, int len) {
    unsigned char header[4];
    memcpy(header, &len, 4);  // 原生字节序，匹配服务端 memcpy(&pack_len, ..., sizeof(int))

    QByteArray packet(reinterpret_cast<const char*>(header), 4);
    packet.append(data, len);

    qint64 total = 0;
    while (total < packet.size()) {
        qint64 n = m_socket->write(packet.constData() + total, packet.size() - total);
        if (n <= 0) return false;
        total += n;
    }
    return true;
}

// 连接状态查询
bool TcpClient::isConnected() const {
    return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

void TcpClient::slot_disconnected() {
    m_recvBuf.clear();
    m_expectedLen = 0;
    Q_EMIT sig_disconnected();
}

// 可读槽：TCP 粘包处理——按 4B 头 + 变长体循环拆包
void TcpClient::onReadyRead() {
    m_recvBuf.append(m_socket->readAll());

    // 缓冲区上限保护：超 64MB 断开连接防 DoS
    if (m_recvBuf.size() > MAX_PACKET_SIZE * 2) {
        qDebug() << "[TcpClient] 接收缓冲溢出(>" << MAX_PACKET_SIZE * 2
                 << "bytes), 断开连接";
        m_socket->abort();
        return;
    }

    while (true) {
        // 等待读取 4 字节长度头
        if (m_expectedLen == 0) {
            if (m_recvBuf.size() < 4) {
                break;
            }
            memcpy(&m_expectedLen, m_recvBuf.constData(), 4);  // 原生字节序
            m_recvBuf.remove(0, 4);

            // 包长度校验：负数或超大值断开连接防 DoS
            if (m_expectedLen < 0 || m_expectedLen > MAX_PACKET_SIZE) {
                qDebug() << "[TcpClient] 非法包长度:" << m_expectedLen
                         << ", 断开连接";
                m_socket->abort();
                return;
            }
        }

        // 等待完整包体到达
        if (m_recvBuf.size() < m_expectedLen) {
            break;
        }

        // 取出完整包体，交给上层处理
        QByteArray body = m_recvBuf.left(m_expectedLen);
        m_recvBuf.remove(0, m_expectedLen);
        m_expectedLen = 0;

        Q_EMIT sig_dealData(body.constData(), body.size());
    }
}

