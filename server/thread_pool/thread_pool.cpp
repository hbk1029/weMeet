#include "thread_pool.h"
#include <algorithm>
#include <exception>
#include <iostream>
using namespace std;

ThreadPool::ThreadPool(int threadCount, int maxQueue)
    : m_maxQueue(max(1, maxQueue))
{
    const int count = max(1, threadCount);
    m_workers.reserve(count);
    for (int i = 0; i < count; i++) {
        m_workers.emplace_back(&ThreadPool::workerLoop, this);
    }
}

ThreadPool::~ThreadPool() {
    stop();
}

void ThreadPool::stop() {
    {
        lock_guard<mutex> lock(m_lock);
        m_stopped = true;
    }
    m_notEmpty.notify_all();
    m_notFull.notify_all();
    for (auto& t : m_workers) {
        if (t.joinable()) t.join();
    }
}

bool ThreadPool::submit(std::function<void()> task) {
    unique_lock<mutex> lock(m_lock);
    m_notFull.wait(lock, [this] {
        return m_stopped.load() || static_cast<int>(m_tasks.size()) < m_maxQueue;
    });
    if (m_stopped.load()) return false;

    m_tasks.push(std::move(task));
    m_notEmpty.notify_one();
    return true;
}

void ThreadPool::workerLoop() {
    while (true) {
        std::function<void()> task;
        {
            unique_lock<mutex> lock(m_lock);
            m_notEmpty.wait(lock, [this] {
                return m_stopped.load() || !m_tasks.empty();
            });
            if (m_stopped.load() && m_tasks.empty()) return;

            task = std::move(m_tasks.front());
            m_tasks.pop();
            m_notFull.notify_one();
        }

        try {
            task();
        } catch (const exception& e) {
            cerr << "[ThreadPool] task exception: " << e.what() << endl;
        } catch (...) {
            cerr << "[ThreadPool] task unknown exception" << endl;
        }
    }
}
