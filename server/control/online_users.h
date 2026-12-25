#pragma once
#include <mutex>
#include <unordered_map>

// 服务端在线用户表：维护 userId ↔ sockfd 双向一对一映射（纯内存、自带独立锁）
class OnlineUsers
{
public:
    // 登录绑定：若同账号已在另一条连接在线，解绑并返回旧 sockfd（供踢下线），否则返回 -1
    int bind(int userId, int sockfd);

    // 断线解绑：返回原登录 userId，未登录连接返回 0
    int unbind(int sockfd);

    int userId(int sockfd) const;  // 按连接查用户（未登录返回 0）
    int sockfd(int userId) const;  // 按用户查连接（不在线返回 -1）

private:
    mutable std::mutex           m_mutex;
    std::unordered_map<int, int> m_userToFd;
    std::unordered_map<int, int> m_fdToUser;
};
