#include "UDPClient.h"
#include "../Mediator/INetMediator.h"
#include <cstring>
#include <process.h>
using namespace std;

// 构造函数：保存中介者指针，初始化成员
UDPClient::UDPClient(INetMediator* mediator)
    : INet(), m_localPort(0), m_serverPort(0)
{
    m_INetMedia = mediator;
}

// 初始化 UDP socket：创建、设置选项、绑定随机端口、启动接收线程
bool UDPClient::initNet()
{
    m_isRunning = 1; // 标记运行状态，在线程启动前设置

    // 1. 创建 UDP socket
    m_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_sock == INVALID_SOCKET) {
        return false;
    }

    // 2. 允许地址复用（避免 TIME_WAIT 时 bind 失败）
    int reuse = 1;
    setsockopt(m_sock, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));

    // 3. 扩大接收缓冲区（2MB），应对音视频突发流量
    int rcvBuf = 8 * 1024 * 1024;  // 8MB：屏幕共享 FU-A 分片洪峰 ~590pps 需要更大缓冲
    setsockopt(m_sock, SOL_SOCKET, SO_RCVBUF, (char*)&rcvBuf, sizeof(rcvBuf));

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
    m_hand = (HANDLE)_beginthreadex(nullptr, 0, &RecvThread, this, 0, nullptr);
    m_isRunning = 1;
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

// 发送数据：通过 UDP 发送到预设的服务器地址
// 参数 to 未使用（UDP 无连接，目标由 setServerAddr 指定），保留以兼容 INet 接口
bool UDPClient::sendData(char* data, int len, long to)
{
    Q_UNUSED(to); // UDP 无连接，忽略 to 参数
    if (!data || len <= 0 || m_sock == INVALID_SOCKET) return false;

    int ret = sendto(m_sock, data, len, 0,
                     (sockaddr*)&m_serverAddr, sizeof(m_serverAddr));
    return ret != SOCKET_ERROR;
}

// 接收线程主循环：阻塞等待 UDP 数据，收到后转发给中介者
void UDPClient::recvData()
{
    char buf[65536]; // UDP 最大报文 64KB-头部，这里用65536覆盖边界
    while (m_isRunning) {
        sockaddr_in fromAddr{};
        int fromLen = sizeof(fromAddr);
        int ret = recvfrom(m_sock, buf, sizeof(buf), 0,
                           (sockaddr*)&fromAddr, &fromLen);
        if (ret == SOCKET_ERROR) {
            // 正常关闭时 m_isRunning=0，不打印错误日志
            break;
        }
        // 转发有效数据到中介者
        if (m_INetMedia && ret > 0) {
            m_INetMedia->transmitData(buf, ret, 0);
        }
    }
}

// 反初始化：停止接收线程，关闭 socket
void UDPClient::uninitNet()
{
    m_isRunning = 0;

    // 先 shutdown 接收端，让阻塞的 recvfrom() 立即返回，线程自然退出
    if (m_sock != INVALID_SOCKET) {
        shutdown(m_sock, SD_RECEIVE);
    }

    // 等待接收线程结束
    if (m_hand) {
        WaitForSingleObject(m_hand, 3000);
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
unsigned __stdcall UDPClient::RecvThread(void* arg)
{
    ((UDPClient*)arg)->recvData();
    return 0;
}
