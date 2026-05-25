#include "network_send_worker.h"
#include "TCPClient.h"
#include <QDebug>

SendThread::SendThread(TCPClient* client, QObject *parent)
    : QThread(parent), m_pClient(client)
{
}

SendThread::~SendThread()
{
    stopAndWait(3000);
}

// ============= 在高优队列中查找并删除一个可丢弃项（摄像头视频帧）=============
// 扫描队列，跳过不可丢弃项（音频/控制），仅删除可丢弃的摄像头帧
bool SendThread::dropDroppableFromHighQueue()
{
    for (int i = 0; i < m_highQueue.size(); ++i) {
        if (m_highDroppable[i]) {
            m_highQueue.removeAt(i);
            m_highDroppable.removeAt(i);
            return true;
        }
    }
    return false;  // 队列中全是音频/控制，无摄像头帧可丢
}

// ============= 主线程入队（线程安全，立即返回）=============
void SendThread::enqueue(const QByteArray& data, SendPriority pri, bool isDroppable)
{
    if (!m_running.load(std::memory_order_acquire)) return;
    if (data.isEmpty()) return;

    QMutexLocker locker(&m_mutex);

    if (pri == SendPriority::HIGH) {
        // 高优队列满 → 仅删除摄像头帧，绝对不碰音频/控制
        if (m_highQueue.size() >= MAX_HIGH_QUEUE) {
            if (!dropDroppableFromHighQueue()) {
                // 全是音频/控制，无处可丢 → 强行丢弃最旧的高优包（极端兜底）
                m_highQueue.dequeue();
                if (!m_highDroppable.isEmpty()) m_highDroppable.removeFirst();
            }
            Q_EMIT sig_cameraFrameDropped();  // 通知编码器：下一帧必须 IDR
        }
        m_highQueue.enqueue(data);
        m_highDroppable.append(isDroppable);
    } else {
        // 低优队列（屏幕共享）：满时丢弃最旧帧，保留最新帧 → 接收端永远看到最新画面
        while (m_lowQueue.size() >= MAX_LOW_QUEUE) {
            m_lowQueue.dequeue();  // 丢弃最旧的屏幕帧
        }
        m_lowQueue.enqueue(data);
        lowQueueDepth.store(m_lowQueue.size(), std::memory_order_release);
    }

    m_cond.wakeOne();
}

// ============= 停止 =============
void SendThread::stopAndWait(int timeoutMs)
{
    m_running.store(false, std::memory_order_release);
    {
        QMutexLocker locker(&m_mutex);
        m_highQueue.clear();
        m_highDroppable.clear();
        m_lowQueue.clear();
        lowQueueDepth.store(0, std::memory_order_release);
        m_cond.wakeAll();
    }
    if (!wait(timeoutMs)) {
        qWarning() << "[SendThread] thread blocked, force terminating";
        terminate();
        wait(1000);
    }
}

// ============= 发送线程主循环 =============
void SendThread::run()
{
    while (m_running.load(std::memory_order_acquire)) {

        // ---- 阻塞等待数据 ----
        m_mutex.lock();
        while (m_highQueue.isEmpty() && m_lowQueue.isEmpty()
               && m_running.load(std::memory_order_acquire)) {
            m_cond.wait(&m_mutex);
        }

        if (!m_running.load(std::memory_order_acquire)) {
            m_mutex.unlock();
            break;
        }

        // ★ 出队：高优绝对优先。仅当高优为空时才取低优
        QByteArray data;
        if (!m_highQueue.isEmpty()) {
            data = m_highQueue.dequeue();
            if (!m_highDroppable.isEmpty()) m_highDroppable.removeFirst();
        } else {
            data = m_lowQueue.dequeue();
            lowQueueDepth.store(m_lowQueue.size(), std::memory_order_release);
        }
        m_mutex.unlock();

        if (data.isEmpty() || !m_pClient) continue;

        // 阻塞网络 I/O（可能耗时数百 ms）
        m_pClient->sendDataRaw(data.constData(), data.size());

        // ★ 发完立刻检查高优队列是否堆积（发送期间新到达的数据）
        // 不回到 wait()，直接非阻塞取下一帧 → 防止屏幕大帧发送后音频排队
        {
            QMutexLocker checkLock(&m_mutex);
            if (m_highQueue.isEmpty() && m_lowQueue.isEmpty()) {
                continue;  // 无数据 → 回到 while 顶部 wait()
            }
            // 有数据 → 不 wait，立即下一轮循环处理
        }
    }
}
