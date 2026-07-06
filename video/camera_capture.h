#ifndef CAMERA_CAPTURE_H
#define CAMERA_CAPTURE_H

#include <QObject>
#include <QImage>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>

class SimulcastEncoder;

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
    SimulcastEncoder* encoder() const { return m_pSimulcastEncoder; }
    void setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock);


private:
    cv::VideoCapture m_camera;
    QTimer* m_pTimer;
    SimulcastEncoder* m_pSimulcastEncoder = nullptr;
    std::atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;

    void start();
    void stop();

private slots:
    void slot_capture();

signals:
    void sig_newFrame(QImage rgbImg);
    void sig_localPreviewFrame(QImage img);
};

#endif // CAMERA_CAPTURE_H
