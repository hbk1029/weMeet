#ifndef SCREEN_CAPTURE_H
#define SCREEN_CAPTURE_H

#include <QObject>
#include <QTimer>
#include <QImage>
#include <QPixmap>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <memory>

class SimulcastEncoder;

using namespace std;

// 工作线程：接收主线程抓取的 QPixmap，完成缩放/转换/编码
class ScreenCaptureWorker : public QObject
{
    Q_OBJECT
public:
    ScreenCaptureWorker(SimulcastEncoder* encoder,
                        atomic<qint64>* pCapMs,
                        QElapsedTimer* pClock,
                        QObject* parent = nullptr);

public slots:
    void slot_processFrame(QPixmap pixmap);   // 工作线程：缩放→转换→编码
    void slot_requestKeyFrame();
    void slot_setBitrate(int bitrate);

signals:
    void sig_previewReady(QImage img);         // 回主线程做本地预览

public:
    SimulcastEncoder* m_pEncoder;
    atomic<qint64>*   m_pCaptureMs;
    QElapsedTimer*    m_pClock;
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
    static constexpr int SCREEN_FRAME_RATE = 25;
    static constexpr int SCREEN_BITRATE = 5000000;

    void setEncoder(SimulcastEncoder* encoder) { m_pSimulcastEncoder = encoder; }
    SimulcastEncoder* encoder() const { return m_pSimulcastEncoder; }
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

signals:
    void sig_localPreviewFrame(QImage img);
    void sig_frameForWorker(QPixmap pixmap);  // 主→工作线程

public slots:
    void slot_start();
    void slot_stop();
    void closeAll(int timeoutMs = 3000);
    void slot_requestKeyFrame();
    void setBitrate(int bitrate);

private slots:
    void slot_capture();   // 主线程：grabWindow + emit

private:
    QTimer*             m_pTimer;
    SimulcastEncoder*   m_pSimulcastEncoder = nullptr;
    QThread*            m_pWorkerThread = nullptr;
    ScreenCaptureWorker* m_pWorker = nullptr;

    atomic<bool> m_isRunning{false};
    int m_frameCount = 0;
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
    int m_skipCount = 0;
};

#endif // SCREEN_CAPTURE_H
