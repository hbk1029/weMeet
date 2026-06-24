#pragma once
#include"INet.h"
#include<string>
#include"def.h"

class TCPClient :public INet {
public:
    bool initNet() override;
	bool sendData(const char* data, int len) override;

    void recvData() override;
    void uninitNet() override;
	void setServerAddr(const char* ip, unsigned short port = _DEF_SERVER_PORT);

    TCPClient(INetMediator* mediator);
	~TCPClient();

private:
	std::string m_serverIP;
	unsigned short m_serverPort;
};
