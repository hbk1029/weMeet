#pragma once
#include<memory>
#include<mutex>
#include<condition_variable>
#include<thread>
#include<vector>
#include"Task/task.h"

class ThreadPool {
public:
    ThreadPool(int thread_max, int thread_min, int queue_max);
    ~ThreadPool();
    bool tp_submit(Task task);
    bool isShutdown() const { return m_thread_shutdown; }
private:
    void enqueue(Task task);
    Task dequeue();
    bool is_queue_empty() const;
    bool is_queue_full() const;
    void workerLoop();
    void monitorLoop();

    int m_thread_max;
    int m_thread_min;
    int m_thread_alive;
    int m_thread_busy;
    int m_thread_exitcode;
    int m_thread_shutdown;
    std::vector<std::thread> m_workers;
    std::thread m_monitor;
    std::unique_ptr<Task[]> m_task_queue;
    int m_queue_front;
    int m_queue_rear;
    int m_queue_size;
    int m_queue_limit;
    std::mutex m_lock;
    std::condition_variable m_not_full;
    std::condition_variable m_not_empty;
};
