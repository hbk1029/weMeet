#pragma once
#include"INet.h"
#include<string>

class TCPClient :public INet {
public:
	bool initNet();
	bool sendData(const char* data, int len, long to) override;

    void recvData();
	void uninitNet();
	void setServerAddr(const char* ip);

	TCPClient(INetMediator* pThis);
	~TCPClient();

private:
	std::string m_serverIP;  // 配置文件读取的 IP，为空则用 _DEF_SERVER_IP
};
