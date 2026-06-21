#pragma once

#include <WinSock2.h>
#include <atomic>
#include <thread>

class INetMediator;

class INet {
public:
	virtual bool initNet() = 0;
	virtual bool sendData(const char* data, int len, long to) = 0;
	virtual void recvData() = 0;
	virtual void uninitNet() = 0;

	INet() : m_sock(INVALID_SOCKET), m_isRunning(1), m_INetMedia(nullptr) {}
	virtual ~INet() = default;

protected:
	SOCKET m_sock;
	std::atomic<int> m_isRunning;
	std::thread m_recvThread;
	INetMediator* m_INetMedia;
};
