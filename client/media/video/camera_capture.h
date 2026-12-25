#ifndef CAMERA_CAPTURE_H
#define CAMERA_CAPTURE_H

#include <QAbstractVideoSurface>
#include <QCamera>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>

class SimulcastEncoder;

class CameraVideoSurface : public QAbstractVideoSurface
{
    Q_OBJECT
public:
    explicit CameraVideoSurface(QObject* parent = nullptr);

    QList<QVideoFrame::PixelFormat> supportedPixelFormats(
        QAbstractVideoBuffer::HandleType handleType = QAbstractVideoBuffer::NoHandle) const override;
    bool present(const QVideoFrame& frame) override;

signals:
    void sig_frameReady(QImage image);

private:
    QElapsedTimer m_rateTimer;
    bool m_loggedRawFormat = false;
};

class CameraCapture : public QObject
{
    Q_OBJECT
public:
    explicit CameraCapture(QObject* parent = nullptr);
    ~CameraCapture() override;

    bool init();
    void destroy();

    static constexpr int IMAGE_WIDTH  = 640;
    static constexpr int IMAGE_HEIGHT = 480;
    static constexpr int FRAME_RATE   = 30;

    void setEncoder(SimulcastEncoder* encoder) { m_pSimulcastEncoder = encoder; }
    void setSessionClock(QElapsedTimer* pClock) { m_pClock = pClock; }

private:
    QCamera* m_pCamera = nullptr;
    CameraVideoSurface* m_pSurface = nullptr;
    SimulcastEncoder* m_pSimulcastEncoder = nullptr;
    QElapsedTimer* m_pClock = nullptr;

signals:
    void sig_localPreviewFrame(QImage img);
};

#endif // CAMERA_CAPTURE_H
