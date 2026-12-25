#include "tcp_server.h"
#include "common/protocol.h"
#include <algorithm>
#include <cerrno>
#include <iostream>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
using namespace std;

namespace {
constexpr size_t MAX_CONNECTIONS = 1024;             // 服务端最大并发 TCP 连接数（留足 fd 余量给 DB/日志）
constexpr size_t MAX_SEND_BUFFER = 4 * 1024 * 1024;  // 单连接发送队列上限 4 MB（防慢客户端撑爆内存）
constexpr int    MAX_PACKET_SIZE = 1024 * 1024;      // 单包长度上限 1 MB
} // namespace

TcpConnection::~TcpConnection()
{
    if (fd >= 0) {
        ::close(fd);
    }
}

TCPServer::TCPServer(function<void(const char*, int, int)> recvCallback,
                     function<void(int)> disconnectCallback)
    : m_listenFd(-1), m_epollFd(-1)
    , m_recvCallback(move(recvCallback))
    , m_disconnectCallback(move(disconnectCallback))
{
    const int workers = std::max(_DEF_THREAD_MIN,
                                 static_cast<int>(std::thread::hardware_concurrency()));
    m_threadPool.reset(new ThreadPool(workers, _DEF_QUEUE_MAX));
}

TCPServer::~TCPServer()
{
    stop();
}

bool TCPServer::start(const std::string& ip, unsigned short port)
{
    int listenFd = createListenSocket(ip, port);
    if (-1 == listenFd) {
        cout << "createListenSocket failed" << endl;
        return false;
    } else {
        cout << "createListenSocket success" << endl;
    }
    m_listenFd = listenFd;
    int epollFd = createEpoll(listenFd);
    if (-1 == epollFd) {
        cout << "createEpoll failed" << endl;
        close(m_listenFd);
        m_listenFd = -1;
        return false;
    } else {
        cout << "createEpoll success" << endl;
    }
    m_epollFd = epollFd;
    return true;
}

bool TCPServer::sendData(const char* data, int len, int sockfd)
{
    if(!data || len <= 0) {
        return false;
    }

    shared_ptr<TcpConnection> conn;
    {
        lock_guard<mutex> lock(m_lock);
        auto it = m_conns.find(sockfd);
        if (it == m_conns.end() || it->second->closed) {
            return false;
        }
        conn = it->second;

        // 单连接发送队列超过 4 MB：对端卡死或恶意不收，放弃写入并准备断开
        if (conn->sendBuf.size() + sizeof(int) + static_cast<size_t>(len) > MAX_SEND_BUFFER) {
            cerr << "[TCPServer] sendBuf full fd=" << sockfd
                 << " size=" << conn->sendBuf.size() << ", closing" << endl;
            shutdown(conn->fd, SHUT_RDWR);
        } else {
            // TCP 分帧格式：4 字节包长 + 包体
            const char* lenBytes = reinterpret_cast<const char*>(&len);
            conn->sendBuf.insert(conn->sendBuf.end(), lenBytes, lenBytes + sizeof(int));
            conn->sendBuf.insert(conn->sendBuf.end(), data, data + len);
            updateEvent(conn);
            return true;
        }
    }

    // 锁外异步关闭，避免调用方持 Kernel 锁时同步触发 onDisconnect 死锁
    if (m_threadPool) {
        m_threadPool->submit([this, conn]() { closeConnection(conn); });
    }
    return false;
}

void TCPServer::closeConnection(int sockfd)
{
    shared_ptr<TcpConnection> conn;
    {
        lock_guard<mutex> lock(m_lock);
        auto it = m_conns.find(sockfd);
        if (it == m_conns.end()) {
            return;
        }
        conn = it->second;
    }
    closeConnection(conn);
}

void TCPServer::run()
{
    eventLoop();
}

void TCPServer::stop()
{
    if (m_threadPool) {
        m_threadPool->stop();
    }
    {
        lock_guard<mutex> lock(m_lock);
        for (auto& kv : m_conns) {
            kv.second->closed = true;
            if (m_epollFd >= 0) {
                epoll_ctl(m_epollFd, EPOLL_CTL_DEL, kv.second->fd, nullptr);
            }
            shutdown(kv.second->fd, SHUT_RDWR);
        }
        m_conns.clear();
    }
    if (m_listenFd >= 0) {
        close(m_listenFd);
        m_listenFd = -1;
    }
    if (m_epollFd >= 0) {
        close(m_epollFd);
        m_epollFd = -1;
    }
}

int TCPServer::createListenSocket(const std::string& ip, unsigned short port)
{
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(-1 == listen_fd) {
        perror("socket call error");
        return -1;
    }
    int reuse = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) == -1) {
        perror("setsockopt SO_REUSEADDR error");
        close(listen_fd);
        return -1;
    }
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

int TCPServer::createEpoll(int listen_fd)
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

void TCPServer::eventLoop()
{
    epoll_event ready_events[_DEF_EPOLL_SIZE];
    while(!m_threadPool->isStopped()) {
        int ready_num = epoll_wait(m_epollFd, ready_events, _DEF_EPOLL_SIZE, 1000);
        if (ready_num < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if(ready_num > 0) {
            for(int i = 0; i < ready_num; i++) {
                int fd = ready_events[i].data.fd;
                uint32_t evs = ready_events[i].events;
                if(fd == m_listenFd) {
                    handleAccept();
                }
                else {
                    if (evs & (EPOLLIN | EPOLLERR | EPOLLHUP))
                        handleRead(fd);
                    if ((evs & EPOLLOUT) && !(evs & (EPOLLERR | EPOLLHUP)))
                        handleWrite(fd);
                }
            }
        }
    }
}

void TCPServer::handleAccept()
{
    sockaddr_in client_addr;
    socklen_t addrlen = sizeof(client_addr);
    int client_fd = accept(m_listenFd, (sockaddr*)&client_addr, &addrlen);
    if(-1 == client_fd) {
        perror("accept call error");
        return;
    }
    // 超过连接数上限直接拒绝新连接，保护在线用户与进程 fd 资源
    {
        lock_guard<mutex> lock(m_lock);
        if (m_conns.size() >= MAX_CONNECTIONS) {
            cerr << "[TCPServer] max connections (" << MAX_CONNECTIONS
                 << ") reached, rejecting fd=" << client_fd << endl;
            ::close(client_fd);
            return;
        }
    }
    fcntl(client_fd, F_SETFL, O_NONBLOCK);

    // 开启内核 TCP KeepAlive：30s 空闲后每 10s 探测一次，连续 3 次无响应自动断开僵尸连接
    int keepAlive = 1;
    int keepIdle  = 30;
    int keepIntvl = 10;
    int keepCnt   = 3;
    setsockopt(client_fd, SOL_SOCKET, SO_KEEPALIVE, &keepAlive, sizeof(keepAlive));
    setsockopt(client_fd, IPPROTO_TCP, TCP_KEEPIDLE, &keepIdle, sizeof(keepIdle));
    setsockopt(client_fd, IPPROTO_TCP, TCP_KEEPINTVL, &keepIntvl, sizeof(keepIntvl));
    setsockopt(client_fd, IPPROTO_TCP, TCP_KEEPCNT, &keepCnt, sizeof(keepCnt));

    auto conn = make_shared<TcpConnection>(client_fd);
    {
        lock_guard<mutex> lock(m_lock);
        m_conns[client_fd] = conn;
    }
    char client_ip[_DEF_IP_SIZE] = "";
    printf("connect %s success\n", inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, _DEF_IP_SIZE));
    struct epoll_event ev{};
    ev.events = EPOLLIN | EPOLLET | EPOLLONESHOT;
    ev.data.fd = client_fd;
    if(epoll_ctl(m_epollFd, EPOLL_CTL_ADD, client_fd, &ev) == -1) {
        perror("epoll_ctl EPOLL_CTL_ADD error");
        lock_guard<mutex> lock(m_lock);
        m_conns.erase(client_fd);
        return;
    }
}

void TCPServer::handleRead(int sockfd)
{
    shared_ptr<TcpConnection> conn;
    {
        lock_guard<mutex> lock(m_lock);
        auto it = m_conns.find(sockfd);
        if (it == m_conns.end() || it->second->closed || it->second->reading) {
            return;
        }
        conn = it->second;
        conn->reading = true;
    }
    if (!m_threadPool->submit([this, conn]() { processRecv(conn); })) {
        lock_guard<mutex> lock(m_lock);
        conn->reading = false;
    }
}

void TCPServer::handleWrite(int sockfd)
{
    shared_ptr<TcpConnection> conn;
    {
        lock_guard<mutex> lock(m_lock);
        auto it = m_conns.find(sockfd);
        if (it == m_conns.end() || it->second->closed || it->second->sending) {
            return;
        }
        conn = it->second;
        conn->sending = true;
    }
    if (!m_threadPool->submit([this, conn]() { processSend(conn); })) {
        lock_guard<mutex> lock(m_lock);
        conn->sending = false;
    }
}

void TCPServer::processSend(shared_ptr<TcpConnection> conn)
{
    while(1) {
        vector<char> buf;
        {
            lock_guard<mutex> lock(m_lock);
            if (conn->closed || conn->sendBuf.empty()) {
                conn->sending = false;
                updateEvent(conn);
                return;
            }
            buf = conn->sendBuf;
        }
        ssize_t send_len = send(conn->fd, buf.data(), buf.size(), MSG_NOSIGNAL);
        if(send_len > 0) {
            lock_guard<mutex> lock(m_lock);
            if (conn->closed) {
                conn->sending = false;
                return;
            }
            conn->sendBuf.erase(conn->sendBuf.begin(), conn->sendBuf.begin() + send_len);
            if (conn->sendBuf.empty()) {
                conn->sending = false;
                updateEvent(conn);
                return;
            }
            continue;
        }
        if (send_len < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            lock_guard<mutex> lock(m_lock);
            conn->sending = false;
            updateEvent(conn);
            return;
        }
        if (send_len < 0 && errno == EINTR) {
            continue;
        }
        cout << "send call error:" << errno << endl;
        {
            lock_guard<mutex> lock(m_lock);
            conn->sending = false;
        }
        closeConnection(conn);
        return;
    }
}

void TCPServer::processRecv(shared_ptr<TcpConnection> conn)
{
    while (1) {
        char tmp[_DEF_BUFFER_SIZE];
        ssize_t recv_len = recv(conn->fd, tmp, sizeof(tmp), 0);
        if(recv_len > 0) {
            conn->recvBuf.insert(conn->recvBuf.end(), tmp, tmp + recv_len);
        }
        else if(0 == recv_len) {
            cout << "client exit (connection closed)" << endl;
            {
                lock_guard<mutex> lock(m_lock);
                conn->reading = false;
            }
            closeConnection(conn);
            return;
        }
        else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                lock_guard<mutex> lock(m_lock);
                conn->reading = false;
                updateEvent(conn);
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            cout << "recv pack_len error, errno=" << errno << endl;
            {
                lock_guard<mutex> lock(m_lock);
                conn->reading = false;
            }
            closeConnection(conn);
            return;
        }
        while (conn->recvBuf.size() >= sizeof(int)) {
            int pack_len = 0;
            memcpy(&pack_len, conn->recvBuf.data(), sizeof(int));
            // 包长至少要能放下一个 4 字节协议号，且不超过 1 MB
            if (pack_len < static_cast<int>(sizeof(packType)) || pack_len > MAX_PACKET_SIZE) {
                cout << "invalid pack_len: " << pack_len << endl;
                {
                    lock_guard<mutex> lock(m_lock);
                    conn->reading = false;
                }
                closeConnection(conn);
                return;
            }
            if (conn->recvBuf.size() < sizeof(int) + static_cast<size_t>(pack_len)) {
                break;
            }
            m_recvCallback(conn->recvBuf.data() + sizeof(int), pack_len, conn->fd);
            conn->recvBuf.erase(conn->recvBuf.begin(),
                                conn->recvBuf.begin() + sizeof(int) + pack_len);
        }
    }
}

void TCPServer::closeConnection(const shared_ptr<TcpConnection>& conn)
{
    if (!conn) return;
    {
        lock_guard<mutex> lock(m_lock);
        if (conn->closed) {
            return;
        }
        conn->closed = true;
        m_conns.erase(conn->fd);
        if (m_epollFd >= 0) {
            epoll_ctl(m_epollFd, EPOLL_CTL_DEL, conn->fd, nullptr);
        }
        shutdown(conn->fd, SHUT_RDWR);
        conn->sendBuf.clear();
    }
    if (m_disconnectCallback) {
        m_disconnectCallback(conn->fd);
    }
}

void TCPServer::updateEvent(const shared_ptr<TcpConnection>& conn)
{
    if (conn->closed || m_epollFd < 0) return;

    uint32_t events = EPOLLET | EPOLLONESHOT;
    if (!conn->reading) {
        events |= EPOLLIN;
    }
    if (!conn->sending && !conn->sendBuf.empty()) {
        events |= EPOLLOUT;
    }
    if (events == (EPOLLET | EPOLLONESHOT)) {
        return;
    }

    struct epoll_event ev{};
    ev.data.fd = conn->fd;
    ev.events = events;

    if (epoll_ctl(m_epollFd, EPOLL_CTL_MOD, conn->fd, &ev) == -1 && errno != ENOENT) {
        perror("updateEvent: epoll_ctl");
    }
}
