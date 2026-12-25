#ifndef SCREEN_CAPTURE_H
#define SCREEN_CAPTURE_H

#include <QObject>
#include <QTimer>
#include <QImage>
#include <QThread>
#include <QElapsedTimer>
#include <QSize>
#include <atomic>
#include "video_frame.h"

class SimulcastEncoder;

// 工作线程：接收主线程抓取的 QImage，完成缩放/YUV 预览转换/编码分发
class ScreenCaptureWorker : public QObject
{
    Q_OBJECT
public:
    explicit ScreenCaptureWorker(QObject* parent = nullptr);
    ~ScreenCaptureWorker() override = default;

public slots:
    void slot_processFrame(QImage source, qint64 captureMs);

signals:
    void sig_previewYuvReady(YuvFrame yuv, int width, int height);
    void sig_frameProcessed();
    void sig_recordingFrameReady(QImage img);

public:
    SimulcastEncoder* m_pEncoder = nullptr;
    QSize m_targetSize{1280, 720};
    int m_frameCounter = 0;

private:
    void processImage(QImage image, qint64 captureMs);
};

// 主线程：定时抓屏（grabWindow + toImage 必须在 GUI 线程执行）
class ScreenCapture : public QObject
{
    Q_OBJECT
public:
    explicit ScreenCapture(QObject* parent = nullptr);
    ~ScreenCapture() override;

    static constexpr int SCREEN_WIDTH      = 1280;
    static constexpr int SCREEN_HEIGHT     = 720;
    static constexpr int SCREEN_FRAME_RATE = 15;
    static constexpr int SCREEN_BITRATE    = 5000000;

    static QSize preferredHighSize();
    static QSize preferredLowSize();
    void setTargetSize(const QSize& size) { m_targetSize = size; }

    void setEncoder(SimulcastEncoder* encoder) { m_pSimulcastEncoder = encoder; }
    void setSessionClock(QElapsedTimer* pClock) { m_pClock = pClock; }

signals:
    void sig_localPreviewYuv(YuvFrame yuv, int width, int height);
    void sig_capturedFrame(QImage source, qint64 captureMs);
    void sig_recordingFrameReady(QImage img);

public slots:
    void slot_start();
    void slot_stop();
    void closeAll();

private slots:
    void slot_capture();

private:
    QTimer* m_pTimer = nullptr;
    SimulcastEncoder* m_pSimulcastEncoder = nullptr;
    QThread* m_pWorkerThread = nullptr;
    ScreenCaptureWorker* m_pWorker = nullptr;

    std::atomic<bool> m_isRunning{false};
    std::atomic<bool> m_framePending{false};
    int m_frameCount = 0;
    QElapsedTimer* m_pClock = nullptr;
    QSize m_targetSize{SCREEN_WIDTH, SCREEN_HEIGHT};
};

#endif // SCREEN_CAPTURE_H
