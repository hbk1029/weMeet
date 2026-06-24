#include "video_capture.h"
#include "tracelog.h"
#include "myfacedetect.h"
#include <QDebug>
#include <QPainter>

using namespace std;

VideoCapture::VideoCapture(QObject *parent) : QObject(parent),
    m_isFaceDetect(false), m_funnyPic(fp_none),
    m_frameCount(0), m_pWorkerThread(nullptr)
{
    // 加载萌拍图片（主线程安全）
    m_tuer.load(":/images/tuer.png");
    m_hat.load(":/images/hat.png");

#ifdef USE_H264
    m_pVideoEncoder = new VideoEnc(IMAGE_WIDTH, IMAGE_HEIGHT, CAMERA_BITRATE,
                                      "baseline", FRAME_RATE, "zerolatency", "superfast", this);
    connect(m_pVideoEncoder, &VideoEnc::sig_videoFrame,
            this, &VideoCapture::sig_videoFrame);
#endif

    m_pEncodeTimer = nullptr;  // slot_startTimerInThread 中创建

    // 将采集编码全部移到 Worker 线程，主线程仅处理 UI 信号
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("VideoCaptureThread");
    connect(m_pWorkerThread, &QThread::started, this, &VideoCapture::slot_startTimerInThread);
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();
}

VideoCapture::~VideoCapture()
{
    if (m_pCaptureTimer) {
        m_pCaptureTimer->stop();
    }
    if (m_pEncodeTimer) {
        m_pEncodeTimer->stop();
    }
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
}

void VideoCapture::slot_startTimerInThread()
{
    // 在 Worker 线程中创建定时器，确保定时器事件在正确线程触发
    m_pCaptureTimer = new QTimer(this);
    connect(m_pCaptureTimer, &QTimer::timeout, this, &VideoCapture::slot_getVideoFrame);

    // 编码定时器：固定节拍 40ms(25fps)，独立于采集，业界标准做法
    m_pEncodeTimer = new QTimer(this);
    m_pEncodeTimer->setTimerType(Qt::PreciseTimer);
    connect(m_pEncodeTimer, &QTimer::timeout, this, &VideoCapture::slot_encodeTick);
}

//摄像头采集 → 人脸检测 → 萌拍 → H.264编码 → 发射信号（全部在 Worker 线程）
void VideoCapture::slot_getVideoFrame()
{
    cv::Mat frame;
    if (!m_cap.read(frame) || frame.empty()) {
        TRACE("VIDEO_CAP read failed");
        return;
    }

    //人脸检测每5帧运行一次，减少 CPU 占用
    vector<cv::Rect> faces;
    if (m_isFaceDetect && m_funnyPic != fp_none && m_frameCount % 5 == 0) {
        FaceDetector::detectAndDisplay(frame, faces);
        if (faces.size() > 0) {
            m_vecLastFace = faces;
        }
    }

    // H.264 编码：缩放 BGR 帧 → 萌拍 → 编码器 → 发射
    cv::Mat frameScaled;
    cv::resize(frame, frameScaled, cv::Size(IMAGE_WIDTH, IMAGE_HEIGHT));

    // 转为 QImage 用于萌拍叠加和本地预览
    cv::Mat frameRGB;
    cv::cvtColor(frameScaled, frameRGB, cv::COLOR_BGR2RGB);
    QImage localImg(frameRGB.data, frameRGB.cols, frameRGB.rows,
                    frameRGB.step, QImage::Format_RGB888);
    localImg = localImg.copy();  // 深拷贝，断开 cv::Mat 共享内存

    // 萌拍：在人脸位置画道具（QPainter 叠加到 QImage 上）
    if (m_isFaceDetect && m_funnyPic != fp_none && !m_vecLastFace.empty()) {
        QImage* tmpImg = nullptr;
        switch (m_funnyPic) {
        case fp_tuer: tmpImg = &m_tuer; break;
        case fp_hat:  tmpImg = &m_hat;  break;
        }
        if (tmpImg && !tmpImg->isNull()) {
            QPainter paint(&localImg);
            for (size_t i = 0; i < m_vecLastFace.size(); ++i) {
                cv::Rect rct = m_vecLastFace[i];
                int x = rct.x + rct.width * 0.5 - tmpImg->width() * 0.5 + 20;
                int y = rct.y - tmpImg->height();
                paint.drawImage(QPoint(x, y), *tmpImg);
            }
        }
    }

    // 本地预览：直接发射带萌拍的 QImage，绕过 H.264 色度丢失
    // 音视频同步：记录摄像头采集时间戳
    if (m_pCaptureMs && m_pClock) {
        m_pCaptureMs->store(m_pClock->elapsed(), memory_order_release);
    }
    Q_EMIT sig_localPreviewFrame(localImg);

    // 采集→编码解耦：存入最新帧，由编码定时器独立节拍消费
    m_latestFrame = localImg;
}

// 编码定时器回调：固定 40ms 节拍消费最新采集帧 → H.264 编码 → 发射视频帧
void VideoCapture::slot_encodeTick()
{
    if (m_latestFrame.isNull()) return;
    m_pVideoEncoder->slot_encode(m_latestFrame);
    m_frameCount++;
}

void VideoCapture::slot_openCamera()
{
    m_cap.open(0);
    if (!m_cap.isOpened()) {
        qWarning() << "[VideoCapture] 摄像头打开失败（Worker 线程）";
        if (m_pCaptureTimer) m_pCaptureTimer->stop();
        return;
    }
    //初始化人脸检测（加载级联文件）
    FaceDetector::FaceDetectInit();
    // 强制下一帧为 IDR，确保切换源后解码器能立即同步 SPS/PPS
    if (m_pVideoEncoder) m_pVideoEncoder->slot_requestKeyFrame();
    if (m_pCaptureTimer) m_pCaptureTimer->start(20);   // 20ms 高频采集（不编码）
    if (m_pEncodeTimer)  m_pEncodeTimer->start(38);    // 38ms 补偿 Qt 定时器抖动 → 稳定 25fps
}

void VideoCapture::slot_closeCamera()
{
    if (m_pCaptureTimer) m_pCaptureTimer->stop();
    if (m_pEncodeTimer)  m_pEncodeTimer->stop();
    if (m_cap.isOpened()) {
        m_cap.release();
    }
    m_vecLastFace.clear();
}

void VideoCapture::slot_requestKeyFrame()
{
    if (m_pVideoEncoder) {
        m_pVideoEncoder->slot_requestKeyFrame();
    }
}

void VideoCapture::setBitrate(int bitrate)
{
    if (m_pVideoEncoder) {
        m_pVideoEncoder->setBitrate(bitrate);
    }
}

void VideoCapture::slot_faceDetect(bool on)
{
    m_isFaceDetect = on;
    if (!on) {
        m_vecLastFace.clear();
    }
}

void VideoCapture::slot_setFunnyPic(int type)
{
    m_funnyPic = type;
    if (type == fp_none) {
        m_vecLastFace.clear();
    }
}
