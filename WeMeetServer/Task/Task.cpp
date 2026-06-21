#include"Task.h"

Task::Task() : m_sockfd(-1), m_handler(nullptr)
{

}

Task::Task(int sockfd, int epfd, std::function<void(int, int)> handler)
    : m_sockfd(sockfd), m_epfd(epfd), m_handler(std::move(handler))
{

}

Task::~Task()
{

}
