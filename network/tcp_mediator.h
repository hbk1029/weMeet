#pragma once
#include "../Mediator/net_mediator.h"
#include <QTcpSocket>
#include <QByteArray>

class TcpMediator : public NetMediator {
	Q_OBJECT
public:
	explicit TcpMediator(QObject* parent = nullptr);
	~TcpMediator() override;

	bool openNet() override;
	void closeNet() override;
	bool sendData(const char* data, int len) override;
	void transmitData(const char* data, int len) override;
	void setServerAddr(const char* ip, unsigned short port) override;
	void onDisconnected() override;
	bool isConnected() const override;

signals:
	void sig_disconnected();

private slots:
	void onReadyRead();
	void onSocketError(QAbstractSocket::SocketError err);

private:
	QTcpSocket* m_socket = nullptr;
	QByteArray m_recvBuf;		// TCP 粘包缓冲
	int m_expectedLen = 0;		// 期待包体长度（0=等待4B头）
	QString m_serverIP;
	unsigned short m_serverPort = 0;
};
