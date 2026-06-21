#include "TCPClient.h"
#include "../Mediator/TCPClientMediator.h"
#include "def.h"
#include <process.h>
#include <string>

bool TCPClient::initNet() {
	//加载库
	WORD version = MAKEWORD(_DEF_VERSION_LOW, _DEF_VERSION_HIGH);
	WSADATA data = {};
	int err = WSAStartup(version, &data);
	if (0 != err) {
		return false;
	}
	if (LOBYTE(data.wVersion) != _DEF_VERSION_LOW || HIBYTE(data.wVersion) != _DEF_VERSION_HIGH) {
		WSACleanup();
		return false;
	}
	//创建套接字
	m_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (INVALID_SOCKET == m_sock) {
		WSACleanup();
		return false;
	}
	//请求建立连接
	sockaddr_in serverAddr;
	serverAddr.sin_family = AF_INET;
	serverAddr.sin_port = htons(_DEF_SERVER_PORT);
	serverAddr.sin_addr.S_un.S_addr = inet_addr(m_serverIP.empty() ? _DEF_SERVER_IP : m_serverIP.c_str());
	err = connect(m_sock, (sockaddr*)&serverAddr, sizeof(serverAddr));
	if (SOCKET_ERROR == err) {
		closesocket(m_sock);
		m_sock = INVALID_SOCKET;
		WSACleanup();
		return false;
	}
	//创建接收线程
	m_isRunning = 1;
	m_hand = (HANDLE)_beginthreadex(nullptr, 0, &RecvThread, this, 0, nullptr);
	return true;
}

bool TCPClient::sendData(char* data, int len, long to) {
	if (!data || len < 0) {
		return false;
	}
	int nSendNum = send(m_sock, (const char*)&len, sizeof(int), 0);
	if (SOCKET_ERROR == nSendNum) {
		return false;
	}
	nSendNum = send(m_sock, data, len, 0);
	if (SOCKET_ERROR == nSendNum) {
		return false;
	}
	return true;
}

void TCPClient::recvData() {
	while (m_isRunning) {
		//先接包大小
		int packLen = 0;
		int nRecvNum = recv(m_sock, (char*)&packLen, sizeof(int), 0);
		if (nRecvNum <= 0) {
			// 0=服务端正常关闭连接, SOCKET_ERROR=异常断开
			break;
		}
		char* recvBuf = new char[packLen];
		//再接包内容
		int offset = 0;
		while (packLen > 0) {
			nRecvNum = recv(m_sock, recvBuf + offset, packLen, 0);
			if (nRecvNum > 0) {
				offset += nRecvNum;
				packLen -= nRecvNum;
			}
			else {
				delete[] recvBuf;
				m_isRunning = 0;
				return;
			}
		}
		//成功接收, 把数据转发到中介者类
		m_INetMedia->transmitData(recvBuf, offset, (long)m_sock);
		delete[] recvBuf; //立即释放
	}
	m_isRunning = 0; //确保退出循环后标记为停止
}

void TCPClient::uninitNet() {
	m_isRunning = 0;
	// 先 shutdown 让阻塞的 recv() 立即返回，线程自然退出
	if (m_sock != INVALID_SOCKET) {
		shutdown(m_sock, SD_BOTH);
	}
	if (m_hand) {
		WaitForSingleObject(m_hand, 3000);
		CloseHandle(m_hand);
		m_hand = nullptr;
	}
	if (m_sock != INVALID_SOCKET) {
		closesocket(m_sock);
		m_sock = INVALID_SOCKET;
	}
	WSACleanup();
}

unsigned __stdcall TCPClient::RecvThread(void* arg) {
	((TCPClient*)arg)->recvData();
	return 0;
}

void TCPClient::setServerAddr(const char* ip) {
	m_serverIP = ip ? ip : "";
}

TCPClient::TCPClient(INetMediator* pThis) {
	m_INetMedia = pThis;
}

TCPClient::~TCPClient() {
	uninitNet();
}
