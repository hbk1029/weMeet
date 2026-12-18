#pragma once
#include <QObject>
#include <QTcpSocket>
#include <QByteArray>

class TcpClient : public QObject {
	Q_OBJECT
public:
	explicit TcpClient(QObject* parent = nullptr);
	~TcpClient() override;

	bool openNet();
	void closeNet();
	bool sendData(const char* data, int len);
	void setServerAddr(const char* ip, unsigned short port) { m_serverIP = QString::fromUtf8(ip); m_serverPort = port; }

	// TCP 独有
	bool isConnected() const;

signals:
	void sig_dealData(const char* data, int len);
	void sig_disconnected();

private slots:
	void slot_disconnected();
	void onReadyRead();

private:
	QString m_serverIP;
	unsigned short m_serverPort = 0;
	QTcpSocket* m_socket = nullptr;
	QByteArray m_recvBuf;		// TCP 粘包缓冲
	int m_expectedLen = 0;		// 期待包体长度（0=等待4B头）
};
