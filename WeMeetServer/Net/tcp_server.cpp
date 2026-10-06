 #include"tcp_server.h"
#include"def.h"
#include<iostream>
#include<cstring>
#include<fcntl.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<arpa/inet.h>
#include"../ThreadPool/thread_pool.h"
using namespace std;

TCPServer::TCPServer(function<void(const char*, int, int)> recvCallback,
                     function<void(int)> disCallback)
    : m_listenfd(-1), m_epfd(-1)
    , m_recvCallback(move(recvCallback))
    , m_disCallback(move(disCallback))
{
    m_pThreadPool.reset(new ThreadPool(_DEF_THREAD_MAX, _DEF_THREAD_MIN, _DEF_QUEUE_MAX));
}

TCPServer::~TCPServer()
{
    uninitNet();
}

bool TCPServer::initNet(const std::string& ip, unsigned short port)
{
    int listen_fd = net_listen_create(ip, port);
    if(-1 == listen_fd) {
        cout << "net_listen_create failed" << endl;
        return false;
    }
    else {
        cout << "net_listen_create success" << endl;
    }
    m_listenfd = listen_fd;
    int epfd = ep_init(listen_fd);
    if(-1 == epfd) {
        cout << "ep_init failed" << endl;
        return false;
    }
    else {
        cout << "ep_init success" << endl;
    }
    m_epfd = epfd;
    return true;
}

bool TCPServer::sendData(const char* data, int len, int sockfd)
{
    if(!data || len <= 0) {
        return false;
    }
    vector<char> package(sizeof(int) + len);
    memcpy(package.data(), &len, sizeof(int));
    memcpy(package.data() + sizeof(int), data, len);

    lock_guard<mutex> lock(m_lock);
    vector<char>& buf = m_sendBuf[sockfd];
    buf.insert(buf.end(), package.begin(), package.end());
    update_event(sockfd, m_epfd);
    return true;
}

void TCPServer::run()
{
    ev_loop();
}

void TCPServer::uninitNet()
{
    close(m_listenfd);
    close(m_epfd);
}

int TCPServer::net_listen_create(const std::string& ip, unsigned short port)
{
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(-1 == listen_fd) {
        perror("socket call error");
        return -1;
    }
#ifdef FEATURE_TCP_REUSE_ADDR
    int reuse = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) == -1) {
        perror("setsockopt SO_REUSEADDR error");
        close(listen_fd);
        return -1;
    }
#endif
    sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &server_addr.sin_addr);
    int err = bind(listen_fd, (sockaddr*)&server_addr, sizeof(server_addr));
    if(-1 == err) {
        perror("bind call error");
        close(listen_fd);
        return -1;
    }
    err = listen(listen_fd, _DEF_TCP_LISTEN_MAX);
    if(-1 == err) {
        perror("listen call error");
        close(listen_fd);
        return -1;
    }
    return listen_fd;
}

int TCPServer::ep_init(int listen_fd)
{
    int epfd = epoll_create(_DEF_EPOLL_SIZE);
    if(epfd < 0) {
        perror("epoll_create call error");
        return -1;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    int err = epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &ev);
    if(-1 == err) {
        close(epfd);
        perror("epoll_ctl call error");
        return -1;
    }
    return epfd;
}

void TCPServer::ev_loop()
{
    epoll_event ready_events[_DEF_EPOLL_SIZE];
    while(!m_pThreadPool->isShutdown()) {
        int ready_num = epoll_wait(m_epfd, ready_events, _DEF_EPOLL_SIZE, 1000);
        if(ready_num > 0) {
            for(int i = 0; i < ready_num; i++) {
                int fd = ready_events[i].data.fd;
                uint32_t evs = ready_events[i].events;
                if(fd == m_listenfd) {
                    handle_accept();
                }
                else {
                    // ⚠️ 必须用 else-if：EPOLLIN|EPOLLOUT 同时置位时，
                    // 独立 if 会导致 deal_recv 和 deal_send 在不同线程并发操作同一 socket 的
                    // m_recvBuf/m_recvLen → 缓冲区损坏 → invalid pack_len → free() 崩溃
                    if (evs & EPOLLIN)
                        handle_read(fd);
                    else if (evs & EPOLLOUT)
                        handle_write(fd);
                }
            }
        }
    }
}

int TCPServer::handle_accept()
{
    sockaddr_in client_addr;
    socklen_t addrlen = sizeof(client_addr);
    int client_fd = accept(m_listenfd, (sockaddr*)&client_addr, &addrlen);
    if(-1 == client_fd) {
        perror("accept call error");
        return -1;
    }
    fcntl(client_fd, F_SETFL, O_NONBLOCK);
#ifdef FEATURE_TCP_RECV_STATE_CLEANUP
    // File descriptors are reused aggressively. A peer that disconnects in
    // the middle of a framed packet can otherwise leave expect_len/buffer
    // state behind and make the next connection on the same fd appear alive
    // while none of its requests are dispatched. Never recycle a descriptor
    // while an old worker still owns it: that worker could otherwise operate
    // on the newly accepted socket after the kernel reuses the integer fd.
    {
        lock_guard<mutex> lock(m_lock);
        if (m_readingFds.find(client_fd) != m_readingFds.end()
                || m_sendingFds.find(client_fd) != m_sendingFds.end()) {
            fprintf(stderr,
                    "[TCPServer] reject fd=%d reuse while old I/O task is active\n",
                    client_fd);
            close(client_fd);
            return -1;
        }
        m_recvLen.erase(client_fd);
        m_recvBuf.erase(client_fd);
        m_sendBuf.erase(client_fd);
    }
#endif
    char client_ip[_DEF_IP_SIZE] = "";
    printf("connect %s success\n", inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, _DEF_IP_SIZE));
    struct epoll_event ev;
    ev.events = EPOLLIN | EPOLLET | EPOLLONESHOT;
    ev.data.fd = client_fd;
    if(epoll_ctl(m_epfd, EPOLL_CTL_ADD, client_fd, &ev) == -1) {
        perror("epoll_ctl EPOLL_CTL_ADD error");
        close(client_fd);
        return -1;
    }
    return 0;
}

int TCPServer::handle_read(int sockfd)
{
    {
        lock_guard<mutex> lock(m_lock);
        if (m_readingFds.find(sockfd) != m_readingFds.end()) {
            return 0;
        }
        m_readingFds.insert(sockfd);
    }
    Task task(sockfd, m_epfd, [this](int fd, int ep) { deal_recv(fd, ep); });
    m_pThreadPool->tp_submit(task);
    return 0;
}

int TCPServer::handle_write(int sockfd)
{
    {
        lock_guard<mutex> lock(m_lock);
        if (m_sendingFds.find(sockfd) != m_sendingFds.end()) {
            return 0;
        }
        m_sendingFds.insert(sockfd);
    }
    Task task(sockfd, m_epfd, [this](int fd, int ep) { deal_send(fd, ep); });
    m_pThreadPool->tp_submit(task);
    return 0;
}

void TCPServer::deal_send(int sockfd, int epfd)
{
    while(1) {
        vector<char> buf;
        {
            lock_guard<mutex> lock(m_lock);
            auto it = m_sendBuf.find(sockfd);
            if(it == m_sendBuf.end()) {
                m_sendingFds.erase(sockfd);
                update_event(sockfd, epfd);
                return;
            }
            buf = it->second;
        }
        int send_len = send(sockfd, buf.data(), buf.size(), 0);
        if(send_len > 0) {
            lock_guard<mutex> lock(m_lock);
            auto it = m_sendBuf.find(sockfd);
            if (it != m_sendBuf.end()) {
                if(send_len == static_cast<int>(buf.size())) {
                    if (it->second.size() == buf.size()) {
                        m_sendBuf.erase(it);
                    } else {
                        it->second.erase(it->second.begin(), it->second.begin() + send_len);
                    }
                    update_event(sockfd, epfd);
                }
                else {
                    it->second.erase(it->second.begin(), it->second.begin() + send_len);
                }
            }
            continue;
        }
        else if(0 == send_len) {
            cout << "send return 0, connection closed" << endl;
            {
                lock_guard<mutex> lock(m_lock);
                m_sendBuf.erase(sockfd);
                m_sendingFds.erase(sockfd);
            }
            m_disCallback(sockfd);
            epoll_ctl(epfd, EPOLL_CTL_DEL, sockfd, nullptr);
            close(sockfd);
            return;
        }
        else {
            if(EAGAIN == errno) {
                lock_guard<mutex> lock(m_lock);
                m_sendingFds.erase(sockfd);
                update_event(sockfd, epfd);
                return;
            }
            else {
                cout << "send call error:" << errno << endl;
                {
                    lock_guard<mutex> lock(m_lock);
                    m_sendBuf.erase(sockfd);
                    m_sendingFds.erase(sockfd);
                }
                m_disCallback(sockfd);
                epoll_ctl(epfd, EPOLL_CTL_DEL, sockfd, nullptr);
                close(sockfd);
                return;
            }
        }
    }
}

void TCPServer::deal_recv(int sockfd, int epfd)
{
    size_t& expect_len = m_recvLen[sockfd];
    vector<char>& buf = m_recvBuf[sockfd];
    while (1) {
        char tmp[_DEF_BUFFER_SIZE];
        int recv_len = recv(sockfd, tmp, sizeof(tmp), 0);
        if(recv_len > 0) {
            buf.insert(buf.end(), tmp, tmp + recv_len);
        }
        else if(0 == recv_len) {
            cout << "client exit (connection closed)" << endl;
            m_disCallback(sockfd);
            {
                lock_guard<mutex> lock(m_lock);
                m_sendBuf.erase(sockfd);
                m_readingFds.erase(sockfd);
#ifdef FEATURE_TCP_RECV_STATE_CLEANUP
                m_recvLen.erase(sockfd);
                m_recvBuf.erase(sockfd);
#endif
            }
            epoll_ctl(epfd, EPOLL_CTL_DEL, sockfd, nullptr);
            close(sockfd);
            return;
        }
        else {
            if (errno == EAGAIN) {
                {
                    lock_guard<mutex> lock(m_lock);
                    m_readingFds.erase(sockfd);
                    update_event(sockfd, epfd);
                }
                return;
            }
            else {
                cout << "recv pack_len error, errno=" << errno << endl;
                m_disCallback(sockfd);
                {
                    lock_guard<mutex> lock(m_lock);
                    m_sendBuf.erase(sockfd);
                    m_readingFds.erase(sockfd);
#ifdef FEATURE_TCP_RECV_STATE_CLEANUP
                    m_recvLen.erase(sockfd);
                    m_recvBuf.erase(sockfd);
#endif
                }
                epoll_ctl(epfd, EPOLL_CTL_DEL, sockfd, nullptr);
                close(sockfd);
                return;
            }
        }
        while(1) {
            if(0 == expect_len) {
                if(buf.size() < sizeof(int)) {
                    break;
                }
                int pack_len;
                memcpy(&pack_len, buf.data(), sizeof(int));
                if(pack_len < 0 || pack_len > 1024 * 1024) {
                    cout << "invalid pack_len" << pack_len << endl;
                    {
                        lock_guard<mutex> lock(m_lock);
                        m_recvLen.erase(sockfd);
                        m_recvBuf.erase(sockfd);
                        m_readingFds.erase(sockfd);
                    }
                    m_disCallback(sockfd);
                    epoll_ctl(epfd, EPOLL_CTL_DEL, sockfd, nullptr);
                    close(sockfd);
                    return;
                }
                expect_len = pack_len;
                buf.erase(buf.begin(), buf.begin() + sizeof(int));
            }
            if(expect_len > 0 && buf.size() >= expect_len) {
                int pack_len = expect_len;
                m_recvCallback(buf.data(), pack_len, sockfd);
                buf.erase(buf.begin(), buf.begin() + pack_len);
                expect_len = 0;
            }
            else {
                break;
            }
        }
    }
}

void TCPServer::update_event(int sockfd, int epfd)
{
    int events = EPOLLET | EPOLLONESHOT;
    events |= EPOLLIN;

    auto it = m_sendBuf.find(sockfd);
    if (it != m_sendBuf.end() && !it->second.empty()) {
        events |= EPOLLOUT;
    }

    struct epoll_event ev;
    ev.data.fd = sockfd;
    ev.events = events;

    if (epoll_ctl(epfd, EPOLL_CTL_MOD, sockfd, &ev) == -1) {
        perror("updateEpollEvent: epoll_ctl");
    }
}
