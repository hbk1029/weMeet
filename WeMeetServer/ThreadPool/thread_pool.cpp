#include"thread_pool.h"
#include <iostream>
#include <cstring>
#include <chrono>
using namespace std;

ThreadPool::ThreadPool(int thread_max, int thread_min, int queue_max) {
    m_thread_max = thread_max;
    m_thread_min = thread_min;
    m_thread_alive = 0;
    m_thread_busy = 0;
    m_thread_exitcode = 0;
    m_thread_shutdown = 0;
    m_workers.resize(thread_max);
    m_task_queue.reset(new Task[queue_max]);
    m_queue_front = 0;
    m_queue_rear = 0;
    m_queue_size = 0;
    m_queue_limit = queue_max;

    for (int i = 0; i < thread_min; i++) {
        try {
            m_workers[i] = thread(&ThreadPool::workerLoop, this);
            cout << "consumer tid " << m_workers[i].get_id() << endl;
            m_thread_alive++;
        } catch (const system_error& e) {
            cout << "create consumer error:" << e.what() << endl;
        }
    }
    try {
        m_monitor = thread(&ThreadPool::monitorLoop, this);
        cout << "monitor tid " << m_monitor.get_id() << endl;
    } catch (const system_error& e) {
        cout << "create monitor error:" << e.what() << endl;
    }
}

ThreadPool::~ThreadPool() {
    m_thread_shutdown = 1;
    m_not_empty.notify_all();
    for (auto& t : m_workers) {
        if (t.joinable()) t.join();
    }
    if (m_monitor.joinable()) m_monitor.join();
}

bool ThreadPool::tp_submit(Task task) {
    if (!m_thread_exitcode) {
        unique_lock<mutex> lock(m_lock);
        while (is_queue_full()) {
            m_not_full.wait(lock);
        }
        enqueue(task);
        m_not_empty.notify_one();
        cout << "producer add task success" << endl;
        return true;
    }
    else {
        cout << "producer add task failed" << endl;
        return false;
    }
}

void ThreadPool::enqueue(Task task) {
    m_task_queue[m_queue_front] = task;
    m_queue_front = (m_queue_front + 1) % m_queue_limit;
    m_queue_size++;
}

Task ThreadPool::dequeue() {
    Task task = m_task_queue[m_queue_rear];
    m_queue_rear = (m_queue_rear + 1) % m_queue_limit;
    m_queue_size--;
    return task;
}

bool ThreadPool::is_queue_empty() const {
    return m_queue_size == 0;
}

bool ThreadPool::is_queue_full() const {
    return m_queue_size == m_queue_limit;
}

void ThreadPool::workerLoop() {
    cout << "consumer " << this_thread::get_id() << " waiting task" << endl;
    while (!m_thread_shutdown) {
        unique_lock<mutex> lock(m_lock);
        while (is_queue_empty()) {
            m_not_empty.wait(lock);
            if (m_thread_shutdown) {
                printf("shutdown close, consumer exit\n");
                return;
            }
            if (m_thread_exitcode > 0) {
                m_thread_exitcode--;
                m_thread_alive--;
                printf("exitcode close, consumer exit\n");
                return;
            }
        }
        Task task = dequeue();
        m_not_full.notify_one();
        m_thread_busy++;
        lock.unlock();
        task.m_handler(task.m_sockfd, task.m_epfd);
        lock.lock();
        m_thread_busy--;
    }
    printf("shutdown close, consumer exit\n");
}

void ThreadPool::monitorLoop() {
    cout << "monitor thread running.." << endl;
    while (!m_thread_shutdown) {
        {
            unique_lock<mutex> lock(m_lock);
            int alive = m_thread_alive;
            int busy = m_thread_busy;
            int idle = alive - busy;
            int task_count = m_queue_size;
            lock.unlock();

            printf("info [alive %d] [busy %d] [idle %d] [B/A %.2f%%] [A/M %.2f%%]\n",
                   alive, busy, idle, static_cast<double>(busy) / alive * 100, static_cast<double>(alive) / m_thread_max * 100);

            // 扩容
            if (task_count >= idle || busy > 0.7 * alive) {
                int add = m_thread_min;
                if (alive + add > m_thread_max) {
                    add = m_thread_max - alive;
                }
                for (int i = 0, count = 0; i < m_thread_max && count < add; i++) {
                    if (!m_workers[i].joinable()) {
                        try {
                            m_workers[i] = thread(&ThreadPool::workerLoop, this);
                            count++;
                            lock.lock();
                            m_thread_alive++;
                            lock.unlock();
                        } catch (const system_error& e) {
                            printf("create consumer error: %s\n", e.what());
                        }
                    }
                }
            }

            // 缩容
            lock.lock();
            if (m_queue_size == 0 && idle >= 2 * busy) {
                int reduce = m_thread_min;
                if (alive - reduce < m_thread_min) {
                    reduce = alive - m_thread_min;
                }
                m_thread_exitcode = reduce;
                lock.unlock();
                for (int i = 0; i < reduce; i++) {
                    m_not_empty.notify_one();
                }
            }
        }
        this_thread::sleep_for(chrono::seconds(3));
    }
    printf("shutdown close, monitor exit\n");
}
