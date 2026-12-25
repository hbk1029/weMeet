#pragma once
#include <QObject>
#include <QUdpSocket>

// Datagram I/O only. Protocol and pacing live in network/rtp and network/rtcp.
class UdpClient : public QObject {
    Q_OBJECT
public:
    explicit UdpClient(QObject* parent = nullptr);
    ~UdpClient() override;
    void setServerAddr(const char* ip, unsigned short port);
    bool start();
    void stop();
    bool sendData(const char* data, int len);
    bool isStarted() const { return m_socket.state() == QAbstractSocket::BoundState; }
    unsigned short localPort() const { return m_socket.localPort(); }
signals:
    void datagramReceived(QByteArray data);
    void closed();
private:
    QUdpSocket m_socket;
    QHostAddress m_serverAddress;
    unsigned short m_serverPort = 0;
};
