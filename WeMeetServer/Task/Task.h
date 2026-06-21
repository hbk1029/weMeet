#pragma once
#include<functional>

class Task {
public:
    int m_sockfd;
    int m_epfd;
    std::function<void(int, int)> m_handler;

public:
    Task();
    Task(int sockfd, int epfd, std::function<void(int, int)> handler);
    ~Task();
};
