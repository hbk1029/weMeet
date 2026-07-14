#pragma once
#include"net.h"
#include<string>
#include"def.h"

class TCPClient :public Net {
public:
    bool initNet() override;
	bool sendData(const char* data, int len) override;

    void recvData() override;
    void uninitNet() override;
	void setServerAddr(const char* ip, unsigned short port = _DEF_TCP_PORT);

    TCPClient(NetMediator* mediator);
	~TCPClient();

private:
	std::string m_serverIP;
	unsigned short m_serverPort;
	std::atomic<bool> m_intentionalShutdown{false};  // 主动关闭标记（uninitNet 设 true，recvData 据此判断是否意外断线）
};
