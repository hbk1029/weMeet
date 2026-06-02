#ifndef SCREEN_SHARE_H
#define SCREEN_SHARE_H

#include <QObject>
#include <QTimer>
#include <QThread>
#include <QImage>
#include <QElapsedTimer>
#include <atomic>
#include "common.h"
#include "encode_worker.h"

class ScreenShare : public QObject
{
    Q_OBJECT
public:
    explicit ScreenShare(QObject *parent = nullptr);
    ~ScreenShare();

signals:
    void sig_videoFrame(QByteArray data);
    void sig_localPreviewFrame(QImage img);
    void sig_frameForEncode(QImage img);

public slots:
    void slot_startCapture();                       // 启动（主线程，不阻塞）
    void slot_stopCapture();                        // 快速停止（主线程，不阻塞）
    void forceStop(int timeoutMs = 3000);            // 阻塞清理：quit+wait+flush
    void slot_requestKeyFrame();                    // 强制下一帧为 IDR（转发到 EncodeWorker）
    void setBitrate(int bitrate);                   // 动态调整码率（RTCP 自适应，跨线程安全）
    // 音视频同步：设置采集时间戳写入位置
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

private slots:
    void slot_captureFrame();

private:
    QTimer* m_pCaptureTimer;
    QThread* m_pWorkerThread;
    EncodeWorker* m_pEncoderWorker;

    std::atomic<bool> m_isRunning{false};
    std::atomic<int> m_pendingFrames{0};
    std::atomic<int>* m_pNetQueueDepth = nullptr;  // 指向 SendThread::lowQueueDepth（全局背压）
    int m_frameCount = 0;
    // 音视频同步：采集时间戳
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    int m_skippedCount = 0;
public:
    // 绑定网络层背压指针（由 MeetingDialog 在创建后调用）
    void setNetBackpressure(std::atomic<int>* pDepth) { m_pNetQueueDepth = pDepth; }
};

#endif // SCREEN_SHARE_H
