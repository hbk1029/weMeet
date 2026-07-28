#pragma once
#include<functional>

class Task {
public:
    int m_sockfd;
    int m_epfd;
    std::function<void(int, int)> m_handler;

    Task() : m_sockfd(-1), m_handler(nullptr) {}
    Task(int sockfd, int epfd, std::function<void(int, int)> handler)
        : m_sockfd(sockfd), m_epfd(epfd), m_handler(std::move(handler)) {}
    ~Task() = default;
};
