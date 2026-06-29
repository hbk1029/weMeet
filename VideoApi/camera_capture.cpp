#include "camera_capture.h"
#include "tracelog.h"
#include <QDebug>

using namespace std;

CameraCapture::CameraCapture(QObject *parent) : QObject(parent)
{
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("CameraCaptureThread");
    connect(m_pWorkerThread, &QThread::started, this, &CameraCapture::slot_init);
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();
}

CameraCapture::~CameraCapture()
{
    if (m_pCaptureTimer) m_pCaptureTimer->stop();
    if (m_pEncodeTimer)  m_pEncodeTimer->stop();

    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }

    if (m_pEncoder) {
        m_pEncoder->deleteLater();
        (void) m_pEncoder.release();
    }
}

void CameraCapture::slot_init()
{
    m_pCaptureTimer = new QTimer(this);
    connect(m_pCaptureTimer, &QTimer::timeout, this, &CameraCapture::slot_capture);

    m_pEncodeTimer = new QTimer(this);
    m_pEncodeTimer->setTimerType(Qt::PreciseTimer);
    connect(m_pEncodeTimer, &QTimer::timeout, this, &CameraCapture::slot_encode);

    m_pEncoder = make_unique<VideoEnc>(IMAGE_WIDTH, IMAGE_HEIGHT, CAMERA_BITRATE,
                                       "baseline", CAMERA_FRAME_RATE,
                                       "zerolatency", "superfast", nullptr);
    connect(m_pEncoder.get(), &VideoEnc::sig_videoFrame,
            this, &CameraCapture::sig_videoFrame);
}

void CameraCapture::slot_capture()
{
    cv::Mat frame;
    if (!m_camera.read(frame) || frame.empty()) {
        TRACE("VIDEO_CAP read failed");
        return;
    }

    // BGR→RGB 缩放
    cv::Mat scaled;
    cv::resize(frame, scaled, cv::Size(IMAGE_WIDTH, IMAGE_HEIGHT));
    cv::cvtColor(scaled, frame, cv::COLOR_BGR2RGB);

    // cv::Mat → QImage（深拷贝，断开共享内存）
    QImage img(frame.data, frame.cols, frame.rows, frame.step, QImage::Format_RGB888);
    img = img.copy();

    // 本地预览
    if (m_pCaptureMs && m_pClock) {
        m_pCaptureMs->store(m_pClock->elapsed(), memory_order_release);
    }
    Q_EMIT sig_localPreviewFrame(img);

    // 存最新帧，编码定时器独立节拍消费
    m_frame = img;
}

void CameraCapture::slot_encode()
{
    if (m_frame.isNull()) return;
    m_pEncoder->slot_encode(m_frame);
}

void CameraCapture::slot_open()
{
    m_camera.open(0);
    if (!m_camera.isOpened()) {
        qWarning() << "[CameraCapture] 摄像头打开失败";
        if (m_pCaptureTimer) m_pCaptureTimer->stop();
        return;
    }

    if (m_pEncoder) m_pEncoder->slot_requestKeyFrame();

    m_pCaptureTimer->start(20);    // 20ms 高频采集
    m_pEncodeTimer->start(38);     // 38ms 补偿抖动 → 稳定 25fps
}

void CameraCapture::slot_close()
{
    if (m_pCaptureTimer) m_pCaptureTimer->stop();
    if (m_pEncodeTimer)  m_pEncodeTimer->stop();
    if (m_camera.isOpened()) m_camera.release();
}

void CameraCapture::slot_requestKeyFrame()
{
    if (m_pEncoder) {
        m_pEncoder->slot_requestKeyFrame();
    }
}

void CameraCapture::setBitrate(int bitrate)
{
    if (m_pEncoder) {
        m_pEncoder->setBitrate(bitrate);
    }
}
