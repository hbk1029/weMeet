#ifndef SCREEN_SHARE_H
#define SCREEN_SHARE_H

#include <QObject>
#include <QTimer>
#include <QThread>
#include <QImage>
#include <QElapsedTimer>
#include <atomic>
#include <memory>
#include "video_enc.h"

using namespace std;

class ScreenShare : public QObject
{
    Q_OBJECT
public:
    explicit ScreenShare(QObject *parent = nullptr);
    ~ScreenShare();

signals:
    void sig_videoFrame(QByteArray data);
    void sig_localPreviewFrame(QImage img);
    void sig_encodeFrame(QImage img);

public slots:
    void slot_start();                       // 启动（主线程，不阻塞）
    void slot_stop();                        // 快速停止（主线程，不阻塞）
    void shutdown(int timeoutMs = 3000);            // 阻塞清理：quit+wait+flush
    void slot_requestKeyFrame();                    // 强制下一帧为 IDR
    void slot_frameDone();                       // 编码器一帧完成 → 背压计数 -1
    void setBitrate(int bitrate);                   // 动态调整码率（RTCP 自适应，跨线程安全）
    VideoEnc* encoder() const { return m_pVideoEncoder.get(); }
    // 音视频同步：设置采集时间戳写入位置
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

private slots:
    void slot_getScreenFrame();

private:
    QTimer* m_pCaptureTimer;
    QThread* m_pWorkerThread;
    unique_ptr<VideoEnc> m_pVideoEncoder;

    atomic<bool> m_isRunning{false};
    atomic<int> m_pendingFrames{0};
    int m_frameCount = 0;
    // 音视频同步：采集时间戳
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    int m_skippedCount = 0;
};

#endif // SCREEN_SHARE_H
