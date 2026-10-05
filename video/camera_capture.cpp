#include "camera_capture.h"
#include "simulcast_encoder.h"
#include "tracelog.h"
#include <QDateTime>
#include <QDebug>
#include <QMetaObject>

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2

CameraCaptureWorker::CameraCaptureWorker(QObject* parent)
    : QObject(parent)
{
}

bool CameraCaptureWorker::slot_init()
{
#ifdef Q_OS_WIN
    m_camera.open(0, cv::CAP_DSHOW);
    if (!m_camera.isOpened()) m_camera.open(0);
#else
    m_camera.open(0);
#endif
    if (!m_camera.isOpened()) {
        TRACE("CAMERA init FAILED");
        return false;
    }
    m_camera.set(cv::CAP_PROP_BUFFERSIZE, 1);
#ifdef Q_OS_WIN
    // Uncompressed webcam delivery commonly falls back to 15/16.7fps at
    // 640x480. MJPEG keeps the USB/device path below the 25fps capture budget.
    m_camera.set(cv::CAP_PROP_FOURCC,
                 cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
#endif
    m_camera.set(cv::CAP_PROP_FRAME_WIDTH, CameraCapture::IMAGE_WIDTH);
    m_camera.set(cv::CAP_PROP_FRAME_HEIGHT, CameraCapture::IMAGE_HEIGHT);
    m_camera.set(cv::CAP_PROP_FPS, CameraCapture::FRAME_RATE);
    TRACE("CAMERA init OK: requested=%dx%d@%d actual=%dx%d@%.1f fourcc=%d worker-thread",
          CameraCapture::IMAGE_WIDTH, CameraCapture::IMAGE_HEIGHT,
          CameraCapture::FRAME_RATE,
          static_cast<int>(m_camera.get(cv::CAP_PROP_FRAME_WIDTH)),
          static_cast<int>(m_camera.get(cv::CAP_PROP_FRAME_HEIGHT)),
          m_camera.get(cv::CAP_PROP_FPS),
          static_cast<int>(m_camera.get(cv::CAP_PROP_FOURCC)));

    m_pTimer = new QTimer(this);
    m_pTimer->setTimerType(Qt::PreciseTimer);
    connect(m_pTimer, &QTimer::timeout, this, &CameraCaptureWorker::slot_capture);
    m_pTimer->start(1000 / CameraCapture::FRAME_RATE);
    return true;
}

void CameraCaptureWorker::slot_stop()
{
    if (m_pTimer) {
        m_pTimer->stop();
        delete m_pTimer;
        m_pTimer = nullptr;
    }
    if (m_camera.isOpened()) m_camera.release();
}

void CameraCaptureWorker::slot_capture()
{
    cv::Mat frame;
    if (!m_camera.read(frame) || frame.empty()) {
        static int emptyCount = 0;
        if (++emptyCount <= 3) TRACE("CAMERA cap empty #%d", emptyCount);
        return;
    }

    cv::Mat scaled;
    if (frame.cols == CameraCapture::IMAGE_WIDTH
            && frame.rows == CameraCapture::IMAGE_HEIGHT) {
        scaled = frame;
    } else {
        cv::resize(frame, scaled,
                   cv::Size(CameraCapture::IMAGE_WIDTH, CameraCapture::IMAGE_HEIGHT));
    }
    cv::Mat rgbFrame;
    cv::cvtColor(scaled, rgbFrame, cv::COLOR_BGR2RGB);
    QImage image(rgbFrame.data, rgbFrame.cols, rgbFrame.rows, rgbFrame.step,
                 QImage::Format_RGB888);
    image = image.copy();

    qint64 captureMs = 0;
    if (m_pCaptureMs && m_pClock) {
        captureMs = m_pClock->elapsed();
        m_pCaptureMs->store(captureMs, std::memory_order_release);
    }
    static int captureCount = 0;
    if (++captureCount <= 3 || captureCount % 30 == 0) {
        TRACE("CAP_TS #%d capMs=%lld wallMs=%lld worker-thread",
              captureCount, captureMs, QDateTime::currentMSecsSinceEpoch());
    }
    Q_EMIT sig_frameReady(image, captureMs);
}

#endif

CameraCapture::CameraCapture(QObject *parent) : QObject{parent},
#ifndef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_pTimer(nullptr)
#else
    m_pCaptureThread(nullptr), m_pWorker(nullptr)
#endif
{
}

CameraCapture::~CameraCapture()
{
    destroy();
}

bool CameraCapture::init()
{
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    if (m_pCaptureThread) return false;

    // The thread outlives this lightweight controller briefly during an
    // asynchronous device close; do not parent it to CameraCapture.
    m_pCaptureThread = new QThread();
    m_pWorker = new CameraCaptureWorker();
    m_pWorker->setCaptureClock(m_pCaptureMs, m_pClock);
    m_pWorker->moveToThread(m_pCaptureThread);
    connect(m_pCaptureThread, &QThread::finished, m_pWorker, &QObject::deleteLater);
    connect(m_pCaptureThread, &QThread::finished,
            m_pCaptureThread, &QObject::deleteLater);
    connect(m_pWorker, &CameraCaptureWorker::sig_frameReady, this,
            [this](const QImage& image, qint64 captureMs) {
        // This direct callback runs on the capture thread. Encoder submission
        // is latest-frame-wins and never performs H.264 work here.
        if (m_pSimulcastEncoder)
            m_pSimulcastEncoder->slot_encodeFrameWithMs(image, captureMs);

#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
        // StatsCollector writes every capture timestamp but stores only one
        // PNG per second. Emitting every frame is therefore required for a
        // truthful Hardware source-cadence gate without large image artifacts.
        Q_EMIT sig_qualityReferenceFrame(image, captureMs);
#endif
        // Local preview is diagnostic UI, not a reason to run a full RGB->YUV
        // conversion on every captured frame.
        if ((++m_previewCounter % 5) == 0)
            Q_EMIT sig_localPreviewFrame(image);
    }, Qt::DirectConnection);

    m_pCaptureThread->start();
    // Device open may take more than a second on Windows. Queue it on the
    // capture thread so camera start/restart cannot freeze the GUI or screen
    // capture timer. Existing callers already tolerate asynchronous first
    // frame delivery and report hardware-open failures from the trace.
    const bool invoked = QMetaObject::invokeMethod(
        m_pWorker, "slot_init", Qt::QueuedConnection);
    if (!invoked) {
        destroy();
        return false;
    }
    return true;
#else
    m_camera.open(0);
    if (!m_camera.isOpened()) {
        TRACE("CAMERA init FAILED");
        return false;
    }
    m_camera.set(cv::CAP_PROP_BUFFERSIZE, 1);
    TRACE("CAMERA init OK: %dx%d", IMAGE_WIDTH, IMAGE_HEIGHT);

    // 定时器直接在主线程运行，消除 QueuedConnection 跨线程延迟
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &CameraCapture::slot_capture);
    start();

    return true;
#endif
}

void CameraCapture::destroy()
{
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    if (!m_pCaptureThread) return;
    QThread* captureThread = m_pCaptureThread;
    CameraCaptureWorker* worker = m_pWorker;

    // Camera drivers can block for hundreds of milliseconds in read/release.
    // Detach this controller immediately and let the capture thread close the
    // device before quitting. QObject context connections prevent any late
    // frame from calling back into a destroyed CameraCapture.
    if (worker && captureThread->isRunning()) {
        disconnect(worker, nullptr, this, nullptr);
        QMetaObject::invokeMethod(worker, [worker, captureThread]() {
            worker->slot_stop();
            captureThread->quit();
        }, Qt::QueuedConnection);
    } else {
        if (worker) worker->deleteLater();
        captureThread->deleteLater();
    }
    m_pWorker = nullptr;
    m_pCaptureThread = nullptr;
    m_previewCounter = 0;
#else
    if (m_pTimer) { stop(); delete m_pTimer; m_pTimer = nullptr; }
    if (m_camera.isOpened()) m_camera.release();
#endif
}

#ifndef FEATURE_RTC_CAPTURE_PIPELINE_V2
void CameraCapture::slot_capture()
{
    cv::Mat frame;
    if (!m_camera.read(frame) || frame.empty()) {
        static int emptyCount = 0;
        if (++emptyCount <= 3)
            TRACE("CAMERA cap empty #%d", emptyCount);
        return;
    }
    static int capCount = 0;
    if (++capCount <= 3 || capCount % 50 == 0)
        TRACE("CAMERA cap #%d %dx%d", capCount, frame.cols, frame.rows);

    cv::Mat scaled;
    cv::resize(frame, scaled, cv::Size(IMAGE_WIDTH, IMAGE_HEIGHT));

    cv::Mat rgbFrame;
    cv::cvtColor(scaled, rgbFrame, cv::COLOR_BGR2RGB);

    QImage img(rgbFrame.data, rgbFrame.cols, rgbFrame.rows, rgbFrame.step, QImage::Format_RGB888);
    img = img.copy();

    qint64 captureMs = 0;
    if (m_pCaptureMs && m_pClock) {
        captureMs = m_pClock->elapsed();
        m_pCaptureMs->store(captureMs, std::memory_order_release);
    }
    // 延迟诊断：记录采集的绝对时间戳
    {
        static int tsCnt = 0;
        if (++tsCnt % 30 == 0)
            TRACE("CAP_TS #%d capMs=%lld wallMs=%lld",
                  tsCnt, captureMs,
                  QDateTime::currentMSecsSinceEpoch());
    }

    Q_EMIT sig_localPreviewFrame(img);

    if (m_pSimulcastEncoder) {
        m_pSimulcastEncoder->slot_encodeFrameWithMs(img, captureMs);
    }
}

void CameraCapture::start()
{
    if (m_pTimer) m_pTimer->start(40);
}

void CameraCapture::stop()
{
    if (m_pTimer) m_pTimer->stop();
}
#endif

void CameraCapture::setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock)
{
    m_pCaptureMs = pCaptureMs;
    m_pClock = pClock;
}
