#pragma once
#include<memory>
#include<mutex>
#include<functional>
#include"../ThreadPool/thread_pool.h"
#include <set>
#include <unordered_map>
#include <vector>
using namespace std;

class TCPServer {
public:
    TCPServer(function<void(const char*, int, int)> recvCallback,
              function<void(int)> disCallback);
    ~TCPServer();
    bool initNet();
    bool sendData(const char* data, int len, int sockfd);
    void run();
    void uninitNet();

    int net_listen_create();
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
    unique_ptr<ThreadPool> m_pThreadPool;
    function<void(const char*, int, int)> m_recvCallback;
    function<void(int)> m_disCallback;
    mutex m_lock;
    unordered_map<int, vector<char>> m_sendBuf;
    unordered_map<int, vector<char>> m_recvBuf;
    unordered_map<int, size_t> m_recvLen;
    set<int> m_sendingFds;
    set<int> m_readingFds;  // 防止同一 socket 的 deal_recv 被提交两次
};
