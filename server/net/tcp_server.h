#pragma once
#include<memory>
#include<mutex>
#include<functional>
#include <string>
#include "thread_pool/thread_pool.h"
#include <unordered_map>
#include <vector>

struct TcpConnection {
    int fd = -1;
    std::vector<char> recvBuf;
    std::vector<char> sendBuf;
    bool reading = false;
    bool sending = false;
    bool closed = false;

    explicit TcpConnection(int sockfd) : fd(sockfd) {}
    ~TcpConnection();
    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;
};

class TCPServer {
public:
    TCPServer(std::function<void(const char*, int, int)> recvCallback,
              std::function<void(int)> disconnectCallback);
    ~TCPServer();
    bool start(const std::string& ip, unsigned short port);
    bool sendData(const char* data, int len, int sockfd);
    void closeConnection(int sockfd);
    void run();
    void stop();

private:
    int createListenSocket(const std::string& ip, unsigned short port);
    int createEpoll(int sockfd);
    void eventLoop();
    void handleAccept();
    void handleRead(int sockfd);
    void handleWrite(int sockfd);
    void processRecv(std::shared_ptr<TcpConnection> conn);
    void processSend(std::shared_ptr<TcpConnection> conn);
    void updateEvent(const std::shared_ptr<TcpConnection>& conn);
    void closeConnection(const std::shared_ptr<TcpConnection>& conn);

    int m_listenFd = -1;
    int m_epollFd = -1;
    std::function<void(const char*, int, int)> m_recvCallback;
    std::function<void(int)> m_disconnectCallback;
    std::mutex m_lock;
    std::unordered_map<int, std::shared_ptr<TcpConnection>> m_conns;
    std::unique_ptr<ThreadPool> m_threadPool;  // 必须放最后：析构时先停线程再毁状态
};
