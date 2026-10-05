#ifndef CAMERA_CAPTURE_H
#define CAMERA_CAPTURE_H

#include <QObject>
#include <QImage>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>

class SimulcastEncoder;

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
class CameraCaptureWorker : public QObject
{
    Q_OBJECT
public:
    explicit CameraCaptureWorker(QObject* parent = nullptr);
    void setCaptureClock(std::atomic<qint64>* captureMs, QElapsedTimer* clock) {
        m_pCaptureMs = captureMs;
        m_pClock = clock;
    }

public slots:
    bool slot_init();
    void slot_stop();

private slots:
    void slot_capture();

signals:
    void sig_frameReady(QImage image, qint64 captureMs);

private:
    cv::VideoCapture m_camera;
    QTimer* m_pTimer = nullptr;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
};
#endif

class CameraCapture : public QObject
{
    Q_OBJECT
public:
    explicit CameraCapture(QObject *parent = nullptr);
    ~CameraCapture();

    bool init();
    void destroy();

    static constexpr int IMAGE_WIDTH  = 640;
    static constexpr int IMAGE_HEIGHT = 480;
    static constexpr int FRAME_RATE = 25;

    void setEncoder(SimulcastEncoder* encoder) { m_pSimulcastEncoder = encoder; }
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock);

private:
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    QThread* m_pCaptureThread = nullptr;
    CameraCaptureWorker* m_pWorker = nullptr;
    int m_previewCounter = 0;
#else
    cv::VideoCapture m_camera;
    QTimer* m_pTimer;
#endif
    SimulcastEncoder* m_pSimulcastEncoder = nullptr;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
#ifndef FEATURE_RTC_CAPTURE_PIPELINE_V2
    void start();
    void stop();

private slots:
    void slot_capture();
#endif

signals:
    void sig_localPreviewFrame(QImage img);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    void sig_qualityReferenceFrame(QImage img, qint64 captureMs);
#endif
};

#endif // CAMERA_CAPTURE_H
