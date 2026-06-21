#pragma once
#include"INet.h"
#include<string>

class TCPClient :public INet {
public:
	bool initNet();
	bool sendData(char* data, int len, long to);

    void recvData();
	void uninitNet();
	void setServerAddr(const char* ip);

	static unsigned __stdcall RecvThread(void* arg);

	TCPClient(INetMediator* pThis);
	~TCPClient();

private:
	string m_serverIP;  // 配置文件读取的 IP，为空则用 _DEF_SERVER_IP
};
