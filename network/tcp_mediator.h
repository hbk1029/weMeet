#pragma once
#include "../Mediator/net_mediator.h"
#include <QTcpSocket>
#include <QByteArray>

class TcpMediator : public NetMediator {
	Q_OBJECT
public:
	TcpMediator(QObject* parent = nullptr);
	~TcpMediator() override;

	bool openNet() override;
	void closeNet() override;
	bool sendData(const char* data, int len) override;
	void transmitData(const char* data, int len) override;

	// TCP 独有
	bool isConnected() const;

signals:
	void sig_disconnected();

private slots:
	void slot_disconnected();
	void onReadyRead();

private:
	QTcpSocket* m_socket = nullptr;
	QByteArray m_recvBuf;		// TCP 粘包缓冲
	int m_expectedLen = 0;		// 期待包体长度（0=等待4B头）
};
