#pragma once

#include <WinSock2.h>
#include <atomic>
#include <thread>

class NetMediator;

class Net {
public:
	virtual bool initNet() = 0;
	virtual bool sendData(const char* data, int len) = 0;
	virtual void recvData() = 0;
	virtual void uninitNet() = 0;

	Net() : m_sock(INVALID_SOCKET), m_isRunning(false), m_pMediator(nullptr) {}
	virtual ~Net() = default;

protected:
	SOCKET m_sock;
	std::atomic<bool> m_isRunning;
	std::thread m_recvThread;
	NetMediator* m_pMediator;
};
