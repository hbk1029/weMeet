#ifndef SCREEN_CAPTURE_H
#define SCREEN_CAPTURE_H

#include <QObject>
#include <QTimer>
#include <QImage>
#include <QPixmap>
#include <QThread>
#include <QElapsedTimer>
#include <QSize>
#include <atomic>

class SimulcastEncoder;

// 工作线程：接收主线程抓取的 QPixmap，完成缩放/转换/编码
class ScreenCaptureWorker : public QObject
{
    Q_OBJECT
public:
    explicit ScreenCaptureWorker(QObject* parent = nullptr);
    ~ScreenCaptureWorker() override;

public slots:
    void slot_processFrame(QPixmap pixmap, qint64 captureMs); // 工作线程：缩放→转换→编码
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    void slot_captureDesktop();               // 工作线程：GDI 抓屏→缩放→编码
#endif

signals:
    void sig_previewReady(QImage img);         // 回主线程做本地预览
    void sig_frameProcessed();                 // 释放主线程单帧背压
    void sig_recordingFrameReady(QImage img);  // 高分辨率帧，仅做轻量共享
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    void sig_qualityReferenceFrame(QImage img, qint64 captureMs);
#endif

public:
    SimulcastEncoder* m_pEncoder;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    QSize             m_targetSize{1280, 720};
    int               m_frameCounter = 0;

private:
    void processImage(QImage image, qint64 captureMs);
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    bool ensureNativeCapture();
    void releaseNativeCapture();
    void* m_screenDc = nullptr;
    void* m_memoryDc = nullptr;
    void* m_bitmap = nullptr;
    void* m_previousBitmap = nullptr;
    void* m_pixels = nullptr;
#endif
};

// 主线程：定时抓屏，grabWindow 只在主线程合法
class ScreenCapture : public QObject
{
    Q_OBJECT
public:
    explicit ScreenCapture(QObject *parent = nullptr);
    ~ScreenCapture();

    static constexpr int SCREEN_WIDTH  = 1280;
    static constexpr int SCREEN_HEIGHT = 720;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    static constexpr int SCREEN_FRAME_RATE = 15;
#else
    static constexpr int SCREEN_FRAME_RATE = 25;
#endif
    static constexpr int SCREEN_BITRATE = 5000000;

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // Choose an even, non-upscaled size within 1600x1000 while preserving the
    // physical primary-screen aspect ratio. The low layer is exactly half.
    static QSize preferredHighSize();
    static QSize preferredLowSize();
    void setTargetSize(const QSize& size) { m_targetSize = size; }
#endif

    void setEncoder(SimulcastEncoder* encoder) { m_pSimulcastEncoder = encoder; }
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

signals:
    void sig_localPreviewFrame(QImage img);
    void sig_frameForWorker(QPixmap pixmap, qint64 captureMs); // 主→工作线程
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    void sig_captureRequested();               // 主→工作线程，仅发轻量抓屏请求
#endif
    void sig_recordingFrameReady(QImage img);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    void sig_qualityReferenceFrame(QImage img, qint64 captureMs);
#endif

public slots:
    void slot_start();
    void slot_stop();
    void closeAll();

private slots:
    void slot_capture();   // 主线程：grabWindow + emit

private:
    QTimer*             m_pTimer;
    SimulcastEncoder*   m_pSimulcastEncoder = nullptr;
    QThread*            m_pWorkerThread = nullptr;
    ScreenCaptureWorker* m_pWorker = nullptr;

    std::atomic<bool> m_isRunning{false};
    std::atomic<bool> m_framePending{false};
    int m_frameCount = 0;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    QSize m_targetSize{SCREEN_WIDTH, SCREEN_HEIGHT};
};

#endif // SCREEN_CAPTURE_H
