#include "control/online_users.h"

int OnlineUsers::bind(int userId, int sockfd)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    // 冲突 1：同一条连接之前登过别的账号，先擦掉旧账号映射，防止串号
    auto oldUser = m_fdToUser.find(sockfd);
    if (oldUser != m_fdToUser.end() && oldUser->second != userId) {
        m_userToFd.erase(oldUser->second);
    }

    // 冲突 2：同一账号之前在另一条连接在线（异地顶号/重连），解绑旧连接并返回给调用方踢下线
    int oldSockfd = -1;
    auto oldFd = m_userToFd.find(userId);
    if (oldFd != m_userToFd.end() && oldFd->second != sockfd) {
        oldSockfd = oldFd->second;
        m_fdToUser.erase(oldSockfd);
    }

    m_userToFd[userId] = sockfd;
    m_fdToUser[sockfd] = userId;
    return oldSockfd;
}

int OnlineUsers::unbind(int sockfd)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_fdToUser.find(sockfd);
    if (it == m_fdToUser.end()) return 0;

    const int uid = it->second;
    m_fdToUser.erase(it);
    m_userToFd.erase(uid);
    return uid;
}

int OnlineUsers::userId(int sockfd) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_fdToUser.find(sockfd);
    return (it != m_fdToUser.end()) ? it->second : 0;
}

int OnlineUsers::sockfd(int userId) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_userToFd.find(userId);
    return (it != m_userToFd.end()) ? it->second : -1;
}
