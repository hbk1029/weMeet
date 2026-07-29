#pragma once
#include<memory>
#include<mutex>
#include<functional>
#include"../ThreadPool/thread_pool.h"
#include <set>
#include <unordered_map>
#include <vector>

class TCPServer {
public:
    TCPServer(std::function<void(const char*, int, int)> recvCallback,
              std::function<void(int)> disCallback);
    ~TCPServer();
    bool initNet(const std::string& ip, unsigned short port);
    bool sendData(const char* data, int len, int sockfd);
    void run();
    void uninitNet();

    int net_listen_create(const std::string& ip, unsigned short port);
    int ep_init(int sockfd);
    void ev_loop();

public:
    int handle_accept();
    int handle_read(int sockfd);
    int handle_write(int sockfd);
    void deal_recv(int sockfd, int epfd);
    void deal_send(int sockfd, int epfd);
    void update_event(int sockfd, int epfd);

private:
    int m_listenfd = -1;
    int m_epfd = -1;
    std::unique_ptr<ThreadPool> m_pThreadPool;
    std::function<void(const char*, int, int)> m_recvCallback;
    std::function<void(int)> m_disCallback;
    std::mutex m_lock;
    std::unordered_map<int, std::vector<char>> m_sendBuf;
    std::unordered_map<int, std::vector<char>> m_recvBuf;
    std::unordered_map<int, size_t> m_recvLen;
    std::set<int> m_sendingFds;
    std::set<int> m_readingFds;
};
