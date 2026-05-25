#pragma once
#include"INet.h"

class TCPClient :public INet {
public:
	bool initNet();
	bool sendData(char* data, int len, long to);
	// 由异步发送线程调用：直接发送（4字节长度头+数据体），不阻塞主线程
	bool sendDataRaw(const char* data, int len);
    void recvData();
	void uninitNet();

	static unsigned __stdcall RecvThread(void* arg);

	TCPClient(INetMediator* pThis);
	~TCPClient();
};
