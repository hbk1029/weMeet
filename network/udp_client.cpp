#include "udp_client.h"
#include "../Mediator/net_mediator.h"
#include <cstring>
#include <thread>
#include <vector>
using namespace std;

// 构造函数：保存中介者指针，初始化成员
UDPClient::UDPClient(NetMediator* mediator)
    : Net(), m_localPort(0), m_serverPort(0)
{
    m_pMediator = mediator;
}

// 初始化 UDP socket：创建、设置选项、绑定随机端口、启动接收线程
bool UDPClient::initNet()
{
    WORD version = MAKEWORD(2, 2);
    WSADATA data = {};
    if (WSAStartup(version, &data) != 0) return false;

    // 1. 创建 UDP socket
    m_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_sock == INVALID_SOCKET) {
        return false;
    }

    // 2. 允许地址复用（避免 TIME_WAIT 时 bind 失败）
    int reuse = 1;
    setsockopt(m_sock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    // 3. 扩大收发缓冲区（8MB），应对音视频突发流量
    int bufSize = 8 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, (char*)&bufSize, sizeof(bufSize));
    setsockopt(m_sock, SOL_SOCKET, SO_SNDBUF, (char*)&bufSize, sizeof(bufSize));

    // 3.5 非阻塞模式：sendto 不阻塞主线程，recvfrom 配合 select 使用
    u_long nonBlock = 1;
    ioctlsocket(m_sock, FIONBIO, &nonBlock);

    // 4. 绑定到系统分配的随机端口
    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = 0;                 // 0 = 由 OS 自动分配端口
    localAddr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&localAddr, sizeof(localAddr)) == SOCKET_ERROR) {
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
        return false;
    }

    // 5. 获取实际分配的端口号
    int addrLen = sizeof(localAddr);
    getsockname(m_sock, (sockaddr*)&localAddr, &addrLen);
    m_localPort = ntohs(localAddr.sin_port);

    // 6. 启动接收线程
    m_recvThread = std::thread(&UDPClient::recvData, this);
    m_isRunning = true;
    return true;
}

// 设置服务端地址：保存 IP/Port，预填充 sockaddr_in 结构供 sendto 使用
void UDPClient::setServerAddr(const char* ip, unsigned short port)
{
    m_serverIP = ip;
    m_serverPort = port;
    memset(&m_serverAddr, 0, sizeof(m_serverAddr));
    m_serverAddr.sin_family = AF_INET;
    m_serverAddr.sin_port = htons(port);
    m_serverAddr.sin_addr.s_addr = inet_addr(ip);
}

// 发送数据：通过 UDP 发送到预设的服务器地址（非阻塞，缓冲区满则丢弃）
bool UDPClient::sendData(const char* data, int len)
{
    if (!data || len <= 0 || m_sock == INVALID_SOCKET) return false;

    int ret = sendto(m_sock, data, len, 0,
                     (sockaddr*)&m_serverAddr, sizeof(m_serverAddr));
    if (ret == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return false;  // 非阻塞模式：发送缓冲区满
        return false;
    }
    return true;
}

// 接收线程主循环：select 等待 → recvfrom → 转发给中介者
void UDPClient::recvData()
{
    std::vector<char> buf(65536); // UDP 最大报文 64KB-头部
    while (m_isRunning) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(m_sock, &readSet);
        timeval timeout = {0, 500000}; // 500ms 超时，及时响应 m_isRunning 变化

        int selRet = select(0, &readSet, nullptr, nullptr, &timeout);
        if (selRet == SOCKET_ERROR) break;
        if (selRet == 0) continue;     // 超时，重新检查 m_isRunning

        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int ret = recvfrom(m_sock, buf.data(), buf.size(), 0,
                           (sockaddr*)&fromAddr, &fromLen);

        if (ret == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) continue;  // 非阻塞模式正常
            break;                                 // 其他错误退出
        }
        if (ret <= 0) continue;
        if (!m_pMediator) continue;

        m_pMediator->transmitData(buf.data(), ret);
    }
}

// 反初始化：停止接收线程，关闭 socket
void UDPClient::uninitNet()
{
    m_isRunning = false;

    // 先 shutdown 接收端，让阻塞的 recvfrom() 立即返回，线程自然退出
    if (m_sock != INVALID_SOCKET) {
        shutdown(m_sock, SD_RECEIVE);
    }

    // 等待接收线程结束
    if (m_recvThread.joinable()) {
        m_recvThread.join();
    }

    // 关闭 socket
    if (m_sock != INVALID_SOCKET) {
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
    }
    WSACleanup();
}
