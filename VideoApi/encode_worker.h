#ifndef ENCODE_WORKER_H
#define ENCODE_WORKER_H

#include <QObject>
#include <QTimer>
#include <QImage>
#include <atomic>
#include "common.h"
#include "h264_encoder.h"
#include "frame_buffer.h"

// 编码 Worker：运行在独立 QThread，不依赖任何 GUI API
// 主线程通过 Qt::QueuedConnection 投递 QImage，Worker 负责 BGR 转换 + H.264 编码
// pendingFrames: 背压计数器指针（指向 ScreenShare::m_pendingFrames）
//   - 主线程抓屏前 fetch_add(1)，若 ≥2 则跳过
//   - Worker 处理完一帧后 fetch_sub(1)
class EncodeWorker : public QObject
{
    Q_OBJECT
public:
    // tune: 摄像头="zerolatency" / 屏幕共享="stillimage"
    // preset: 摄像头="fast" / 屏幕共享="superfast"(降低编码耗时防积压)
    explicit EncodeWorker(int width, int height, int bitrate,
                          const char* profile, int fps,
                          const char* tune, const char* preset,
                          std::atomic<int>* pendingFrames,
                          QObject *parent = nullptr);
    ~EncodeWorker();

signals:
    void sig_videoFrame(QByteArray data);  // H.264 编码数据
    void sig_stopped();                     // Worker 已完成停止清理（通知主线程）

public slots:
    void slot_receiveFrame(QImage img);
    void slot_start();
    void slot_stop();  // 停止 + 清空队列 + 发射 sig_stopped
    void slot_requestKeyFrame();  // 强制下一帧为 IDR（新成员加入时触发）
    void slot_setBitrate(int bitrate);  // 动态调整码率（RTCP 自适应）

private slots:
    void slot_consumeFrame();             // 定时器触发：从 FrameBuffer 取帧编码

private:
    H264Encoder* m_pEncoder;
    FrameBuffer* m_pFrameBuffer;
    QTimer* m_pConsumeTimer;
    std::atomic<bool> m_isRunning{false};
    std::atomic<int>* m_pPendingFrames;  // 指向 ScreenShare 的背压计数器（非所有者）
    int m_width;
    int m_height;
    int m_frameCount = 0;  // 接收帧计数器（可重置，避免 static 残留）
};

#endif // ENCODE_WORKER_H
