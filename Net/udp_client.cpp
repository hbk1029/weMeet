#include "udp_client.h"
#include "../Mediator/INetMediator.h"
#include <iostream>
#include <cstring>
using namespace std;

// 构造函数：保存中介者指针，初始化成员
UdpClient::UdpClient(INetMediator* mediator)
    : INet(), m_localPort(0), m_serverPort(0)
{
    m_INetMedia = mediator;
}

// 初始化 UDP socket：创建、设置选项、绑定随机端口、启动接收线程
bool UdpClient::initNet()
{
    m_isRunning = 1; // 标记运行状态，在线程启动前设置

    // 1. 创建 UDP socket
    m_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_sock == INVALID_SOCKET) {
        cout << "UdpClient: socket error:" << WSAGetLastError() << endl;
        return false;
    }

    // 2. 允许地址复用（避免 TIME_WAIT 时 bind 失败）
    int reuse = 1;
    setsockopt(m_sock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    // 3. 扩大接收缓冲区（2MB），应对音视频突发流量
    int rcvBuf = 2 * 1024 * 1024;
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, (char*)&rcvBuf, sizeof(rcvBuf));

    // 4. 绑定到系统分配的随机端口
    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = 0;                 // 0 = 由 OS 自动分配端口
    localAddr.sin_addr.s_addr = INADDR_ANY;
    if (bind(m_sock, (sockaddr*)&localAddr, sizeof(localAddr)) == SOCKET_ERROR) {
        cout << "UdpClient: bind error:" << WSAGetLastError() << endl;
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
        return false;
    }

    // 5. 获取实际分配的端口号
    int addrLen = sizeof(localAddr);
    getsockname(m_sock, (sockaddr*)&localAddr, &addrLen);
    m_localPort = ntohs(localAddr.sin_port);
    cout << "UdpClient: bound to port " << m_localPort << endl;

    // 6. 启动接收线程
    m_hand = (HANDLE)_beginthreadex(nullptr, 0, &RecvThread, this, 0, nullptr);
    m_isRunning = 1;
    return true;
}

// 设置服务端地址：保存 IP/Port，预填充 sockaddr_in 结构供 sendto 使用
void UdpClient::setServerAddr(const char* ip, unsigned short port)
{
    m_serverIP = ip;
    m_serverPort = port;
    memset(&m_serverAddr, 0, sizeof(m_serverAddr));
    m_serverAddr.sin_family = AF_INET;
    m_serverAddr.sin_port = htons(port);
    m_serverAddr.sin_addr.s_addr = inet_addr(ip);
}

// 发送数据：通过 UDP 发送到预设的服务器地址
// 参数 to 未使用（UDP 无连接，目标由 setServerAddr 指定），保留以兼容 INet 接口
bool UdpClient::sendData(char* data, int len, long to)
{
    Q_UNUSED(to); // UDP 无连接，忽略 to 参数
    if (!data || len <= 0 || m_sock == INVALID_SOCKET) return false;

    int ret = sendto(m_sock, data, len, 0,
                     (sockaddr*)&m_serverAddr, sizeof(m_serverAddr));
    return ret != SOCKET_ERROR;
}

// 接收线程主循环：阻塞等待 UDP 数据，收到后转发给中介者
void UdpClient::recvData()
{
    char buf[65536]; // UDP 最大报文 64KB-头部，这里用65536覆盖边界
    while (m_isRunning) {
        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int ret = recvfrom(m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (ret == SOCKET_ERROR) {
            // 正常关闭时 m_isRunning=0，不打印错误日志
            if (m_isRunning)
                cout << "UdpClient: recvfrom error:" << WSAGetLastError() << endl;
            break;
        }
        // 转发有效数据到中介者
        if (m_INetMedia && ret > 0) {
            m_INetMedia->transmitData(buf, ret, 0);
        }
    }
}

// 反初始化：停止接收线程，关闭 socket
void UdpClient::uninitNet()
{
    m_isRunning = 0; // 通知 recvData 循环退出

    // 等待接收线程结束，超时则强制终止
    if (m_hand) {
        if (WAIT_TIMEOUT == WaitForSingleObject(m_hand, 500)) {
            TerminateThread(m_hand, -1);
        }
        CloseHandle(m_hand);
        m_hand = nullptr;
    }

    // 关闭 socket
    if (m_sock != INVALID_SOCKET) {
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
    }
}

// 静态线程入口：转发到实例的 recvData()
unsigned __stdcall UdpClient::RecvThread(void* arg)
{
    ((UdpClient*)arg)->recvData();
    return 0;
}
