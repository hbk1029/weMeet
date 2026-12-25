#pragma once
#include<atomic>
#include <functional>
#include<mutex>
#include<condition_variable>
#include<queue>
#include<thread>
#include<vector>

class ThreadPool {
public:
    ThreadPool(int threadCount, int maxQueue);
    ~ThreadPool();
    bool submit(std::function<void()> task);
    void stop();
    bool isStopped() const { return m_stopped.load(); }
private:
    void workerLoop();

    std::atomic<bool> m_stopped{false};
    std::vector<std::thread> m_workers;
    std::queue<std::function<void()>> m_tasks;
    int m_maxQueue;
    std::mutex m_lock;
    std::condition_variable m_notFull;
    std::condition_variable m_notEmpty;
};
