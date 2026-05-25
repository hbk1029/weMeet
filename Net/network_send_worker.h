#ifndef NETWORK_SEND_WORKER_H
#define NETWORK_SEND_WORKER_H

#include <QThread>
#include <QQueue>
#include <QMutex>
#include <QWaitCondition>
#include <QByteArray>
#include <atomic>

class TCPClient;

// 流优先级：防止屏幕共享大帧阻塞音频/摄像头/控制信令
enum class SendPriority {
    HIGH = 0,  // 音频、控制、摄像头视频
    LOW  = 1   // 屏幕共享视频（大帧，可丢弃）
};

// 独立网络发送线程：双优先级队列 + 智能丢帧 + 全局背压
//
// 主线程（生产者）：enqueue(data, pri) → 推入对应队列 → 立即返回
// 发送线程（消费者）：while 循环优先排空 HIGH 队列，仅当 HIGH 为空时才发送 LOW
//
// 丢帧策略：仅丢弃 LOW 队列（屏幕共享），绝不触碰 HIGH 队列（音频/摄像头/控制）
class SendThread : public QThread
{
    Q_OBJECT
public:
    explicit SendThread(TCPClient* client, QObject *parent = nullptr);
    ~SendThread();

    // 主线程调用：入队（线程安全，立即返回）
    // isDroppable: 高优队列满时仅丢弃 droppable 项（摄像头帧），音频/控制永远不丢
    void enqueue(const QByteArray& data, SendPriority pri, bool isDroppable = false);

    // 主线程调用：优雅停止
    void stopAndWait(int timeoutMs = 3000);

    // 全局背压：低优队列当前积压量（ScreenShare 在抓屏前应检查此值）
    std::atomic<int> lowQueueDepth{0};
    int getScreenQueueSize() const { return lowQueueDepth.load(std::memory_order_acquire); }

signals:
    // 摄像头帧被丢弃时触发 → 通知编码器下一帧强制输出 IDR
    void sig_cameraFrameDropped();

protected:
    void run() override;

private:
    // 在高优队列中查找并删除一个可丢弃项（摄像头视频帧），返回是否成功
    bool dropDroppableFromHighQueue();

    TCPClient* m_pClient;

    QQueue<QByteArray> m_highQueue;
    QQueue<QByteArray> m_lowQueue;
    QMutex m_mutex;
    QWaitCondition m_cond;
    std::atomic<bool> m_running{true};

    static constexpr int MAX_HIGH_QUEUE = 100;  // 高优上限（~2s 音频+摄像头缓冲）
    static constexpr int MAX_LOW_QUEUE  = 2;   // 低优上限：仅保留最新2帧，旧帧丢弃以减少延迟

    // 逐包元数据：记录高优队列中每项是否可丢弃
    QList<bool> m_highDroppable;
};

#endif // NETWORK_SEND_WORKER_H
