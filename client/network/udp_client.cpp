#include "udp_client.h"
#include "common/trace_log.h"
#include <QNetworkProxy>

UdpClient::UdpClient(QObject* parent) : QObject(parent)
{
    m_socket.setProxy(QNetworkProxy::NoProxy);
    connect(&m_socket, &QUdpSocket::readyRead, this, [this]() {
        while (m_socket.hasPendingDatagrams()) {
            QByteArray data(static_cast<int>(m_socket.pendingDatagramSize()), Qt::Uninitialized);
            const qint64 n = m_socket.readDatagram(data.data(), data.size());
            if (n >= 0) {
                data.resize(static_cast<int>(n));
                Q_EMIT datagramReceived(data);
            } else break;
        }
    });
}

UdpClient::~UdpClient() { stop(); }

void UdpClient::setServerAddr(const char* ip, unsigned short port)
{
    m_serverAddress = QHostAddress(QString::fromUtf8(ip));
    m_serverPort = port;
}

bool UdpClient::start()
{
    if (m_socket.state() == QAbstractSocket::BoundState) return true;
    if (!m_socket.bind(QHostAddress::Any, 0, QUdpSocket::ShareAddress)) return false;
    constexpr int bufferBytes = 8 * 1024 * 1024;
    m_socket.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, bufferBytes);
    m_socket.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, bufferBytes);
    TRACE("UDP_SOCKET_BUFFERS requested=%d recv=%d send=%d", bufferBytes,
          m_socket.socketOption(QAbstractSocket::ReceiveBufferSizeSocketOption).toInt(),
          m_socket.socketOption(QAbstractSocket::SendBufferSizeSocketOption).toInt());
    return true;
}

void UdpClient::stop()
{
    m_socket.close();
    Q_EMIT closed();
}

bool UdpClient::sendData(const char* data, int len)
{
    if (!data || len <= 0 || m_socket.state() != QAbstractSocket::BoundState) return false;
    return m_socket.writeDatagram(data, len, m_serverAddress, m_serverPort) == len;
}
