#pragma once
#include <QObject>
#include <QString>

class NetMediator : public QObject {
    Q_OBJECT
public:
    NetMediator() = default;
    ~NetMediator() override;

    // ── 共享实现 ──
    void setServerAddr(const char* ip, unsigned short port) {
        m_serverIP = QString::fromUtf8(ip);
        m_serverPort = port;
    }

    // ── 必须覆写（TCP/UDP 实现完全不同）──
    virtual bool openNet() = 0;
    virtual void closeNet() = 0;
    virtual bool sendData(const char* data, int len) = 0;
    virtual void transmitData(const char* data, int len) = 0;

signals:
    void sig_dealData(const char* data, int len);

protected:
    QString m_serverIP;
    unsigned short m_serverPort = 0;
};
