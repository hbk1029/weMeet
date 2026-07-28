#include "camera_capture.h"
#include "simulcast_encoder.h"
#include "tracelog.h"
#include <QDateTime>
#include <QDebug>

CameraCapture::CameraCapture(QObject *parent) : QObject{parent},
    m_pTimer(nullptr)
{
}

CameraCapture::~CameraCapture()
{
    destroy();
}

bool CameraCapture::init()
{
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
}

void CameraCapture::destroy()
{
    if (m_pTimer) { stop(); delete m_pTimer; m_pTimer = nullptr; }
    if (m_camera.isOpened()) m_camera.release();
}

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

    cv::Mat src = m_beauty.isEnabled() ? m_beauty.apply(scaled) : scaled;

    cv::Mat rgbFrame;
    cv::cvtColor(src, rgbFrame, cv::COLOR_BGR2RGB);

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

void CameraCapture::setCaptureClock(std::atomic<qint64>* pCaptureMs, QElapsedTimer* pClock)
{
    m_pCaptureMs = pCaptureMs;
    m_pClock = pClock;
}

void CameraCapture::start()
{
    if (m_pTimer) m_pTimer->start(40);
}

void CameraCapture::stop()
{
    if (m_pTimer) m_pTimer->stop();
}
