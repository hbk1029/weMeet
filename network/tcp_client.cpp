#include "tcp_client.h"
#include "../Mediator/tcp_client_mediator.h"
#include "def.h"
#include <thread>
#include <vector>
#include <string>

bool TCPClient::initNet() {
	m_intentionalShutdown = false;  // 重置意外断线标记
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
	serverAddr.sin_port = htons(m_serverPort);
	serverAddr.sin_addr.S_un.S_addr = inet_addr(m_serverIP.empty() ? _DEF_SERVER_IP : m_serverIP.c_str());
	err = connect(m_sock, (sockaddr*)&serverAddr, sizeof(serverAddr));
	if (SOCKET_ERROR == err) {
		closesocket(m_sock);
		m_sock = INVALID_SOCKET;
		WSACleanup();
		return false;
	}
	//创建接收线程
	m_isRunning = true;
	m_recvThread = std::thread(&TCPClient::recvData, this);
	return true;
}

bool TCPClient::sendData(const char* data, int len) {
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
		// 1. 读包长度（4 字节头）
		int packLen = 0;
		int nRecvNum = recv(m_sock, (char*)&packLen, sizeof(int), 0);

		// 0=对端正常关闭连接, SOCKET_ERROR=断线
		if (nRecvNum <= 0) break;

		// 2. 读包体（循环直到收满 packLen 字节）
		std::vector<char> recvBuf(packLen);
		int offset = 0;
		while (packLen > 0) {
			nRecvNum = recv(m_sock, recvBuf.data() + offset, packLen, 0);
			// 内层 recv 失败 → 停止收包线程
			if (nRecvNum <= 0) { m_isRunning = false; return; }
			offset  += nRecvNum;
			packLen -= nRecvNum;
		}

		// 3. 完整包收到，转发给中介者
		m_pMediator->transmitData(recvBuf.data(), offset);
	}
	// 循环退出：如果不是主动关闭（uninitNet 未调用），通知上层断线
	if (!m_intentionalShutdown && m_pMediator) {
		m_pMediator->onDisconnected();
	}
	m_isRunning = false; // 退出循环后确保标记停止
}

void TCPClient::uninitNet() {
	m_intentionalShutdown = true;  // 标记主动关闭，recvData 不会误报断线
	m_isRunning = false;
	// 先 shutdown 让阻塞的 recv() 立即返回，线程自然退出
	if (m_sock != INVALID_SOCKET) {
		shutdown(m_sock, SD_BOTH);
	}
	if (m_recvThread.joinable()) {
		m_recvThread.join();
	}
	if (m_sock != INVALID_SOCKET) {
		closesocket(m_sock);
		m_sock = INVALID_SOCKET;
	}
	WSACleanup();
}

void TCPClient::setServerAddr(const char* ip, unsigned short port) {
	m_serverIP = ip ? ip : "";
	m_serverPort = port;
}

TCPClient::TCPClient(NetMediator* mediator) {
    m_pMediator = mediator;
}

TCPClient::~TCPClient() {
	uninitNet();
}
