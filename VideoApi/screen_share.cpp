#include "screen_share.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QPixmap>
#include <QImage>

ScreenShare::ScreenShare(QObject *parent) : QObject(parent),
    m_pTimer(nullptr), m_pConsumeTimer(nullptr), m_pWorkerThread(nullptr),
    m_pEncoder(nullptr), m_pFrameBuffer(nullptr), m_frameCount(0)
{
    // H.264 编码器：屏幕分辨率
    m_pEncoder = new H264Encoder(SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_BITRATE, this);
    // QByteArray 跨线程安全深拷贝
    connect(m_pEncoder, &H264Encoder::sig_encodedPacket, this,
            [this](const char* data, int len) {
        Q_EMIT sig_videoFrame(QByteArray(data, len));
    });

    // 帧缓冲队列：采集线程快速入队，消费线程取最新帧编码
    m_pFrameBuffer = new FrameBuffer(3);

    // Worker 线程
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("ScreenShareThread");
    connect(m_pWorkerThread, &QThread::started, this, [this]() {
        // 在 Worker 线程中创建定时器
        m_pTimer = new QTimer(this);
        connect(m_pTimer, &QTimer::timeout, this, &ScreenShare::slot_captureFrame);

        m_pConsumeTimer = new QTimer(this);
        connect(m_pConsumeTimer, &QTimer::timeout, this, &ScreenShare::slot_consumeFrame);
    });
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();
}

ScreenShare::~ScreenShare()
{
    if (m_pTimer) m_pTimer->stop();
    if (m_pConsumeTimer) m_pConsumeTimer->stop();
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
}

void ScreenShare::slot_openScreen()
{
    // 强制下一帧为 IDR，确保切换源后解码器能立即同步 SPS/PPS
    if (m_pEncoder) m_pEncoder->slot_requestKeyFrame();
    if (m_pTimer)    m_pTimer->start(1000 / FRAME_RATE);
    if (m_pConsumeTimer) m_pConsumeTimer->start(1000 / FRAME_RATE);
    m_frameCount = 0;
}

void ScreenShare::slot_closeScreen()
{
    if (m_pTimer) m_pTimer->stop();
    if (m_pConsumeTimer) m_pConsumeTimer->stop();
    m_pFrameBuffer->clear();
}

void ScreenShare::slot_captureFrame()
{
    // Qt 桌面采集：grabWindow(0) = 全屏
    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return;

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) return;

    // 缩放到目标分辨率
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
    image = image.scaled(SCREEN_WIDTH, SCREEN_HEIGHT, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    // 发射本地预览（绕过 H.264 编码，直接显示）
    Q_EMIT sig_localPreviewFrame(image);

    m_frameCount++;
    if (m_frameCount <= 3 || m_frameCount % 30 == 0)
        TRACE("SCREEN_CAP frame=%d", m_frameCount);

    // QImage → cv::Mat BGR（H264Encoder 需要 BGR 格式）
    // 确保连续内存
    QImage rgbCopy = image.convertToFormat(QImage::Format_RGB888);
    cv::Mat matRgb(rgbCopy.height(), rgbCopy.width(), CV_8UC3,
                   rgbCopy.bits(), rgbCopy.bytesPerLine());
    cv::Mat frameBGR = matRgb.clone();
    cv::cvtColor(frameBGR, frameBGR, cv::COLOR_RGB2BGR);

    // 入队到 FrameBuffer
    QByteArray frameData(reinterpret_cast<const char*>(frameBGR.data),
                          static_cast<int>(frameBGR.total() * frameBGR.elemSize()));
    m_pFrameBuffer->push(frameData, m_frameCount);
}

void ScreenShare::slot_consumeFrame()
{
    QByteArray frameData;
    int64_t pts;
    if (!m_pFrameBuffer->popLatest(frameData, pts)) return;

    cv::Mat frameBGR(SCREEN_HEIGHT, SCREEN_WIDTH, CV_8UC3,
                      const_cast<char*>(frameData.constData()));
    if (frameBGR.empty()) return;

    m_pEncoder->setPts(pts);
    m_pEncoder->slot_encode(frameBGR);
}
