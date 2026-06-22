#include "screen_share.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QPixmap>
#include <QImage>
#include <QDebug>

using namespace std;

ScreenShare::ScreenShare(QObject *parent) : QObject(parent),
    m_pCaptureTimer(nullptr), m_pWorkerThread(nullptr)
{
    m_pCaptureTimer = new QTimer(this);
    connect(m_pCaptureTimer, &QTimer::timeout, this, &ScreenShare::slot_getScreenFrame);

    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("ScreenEncodeThread");

    // 编码器无父对象，手动管理生命周期（跨线程不能有 QObject parent）
    m_pVideoEncoder = std::make_unique<VideoEnc>(SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_BITRATE,
                                      "main", SCREEN_FRAME_RATE,
                                      "zerolatency", "superfast", nullptr);
    m_pVideoEncoder->moveToThread(m_pWorkerThread);

    // 抓屏帧 → 编码器（跨线程，Qt 自动 QueuedConnection）
    connect(this, &ScreenShare::sig_encodeFrame,
            m_pVideoEncoder.get(), &VideoEnc::slot_encode);

    // 编码完成 → 背压 -1
    connect(m_pVideoEncoder.get(), &VideoEnc::sig_frameDone,
            this, &ScreenShare::slot_frameDone);

    // 编码输出 → 转发给外部
    connect(m_pVideoEncoder.get(), &VideoEnc::sig_videoFrame,
            this, &ScreenShare::sig_videoFrame);

    m_pWorkerThread->start();
}

ScreenShare::~ScreenShare()
{
    shutdown(3000);
    m_pVideoEncoder.reset();
}

// ========== 快速停止（主线程，非阻塞，用于按钮响应）==========
void ScreenShare::slot_stop()
{
    m_isRunning.store(false, memory_order_release);
    m_pCaptureTimer->stop();
    m_pendingFrames.store(0, memory_order_release);

    // 异步通知编码器排空缓冲
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "slot_flush",
                                  Qt::QueuedConnection);
    }
}

// ========== 强制停止（阻塞清理，用于析构/重建前）==========
void ScreenShare::shutdown(int timeoutMs)
{
    m_isRunning.store(false, memory_order_release);
    m_pCaptureTimer->stop();
    m_pendingFrames.store(0, memory_order_release);

    if (!m_pWorkerThread || !m_pWorkerThread->isRunning()) return;

    // 1. 排队排空编码器到 Worker 线程
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "slot_flush",
                                  Qt::QueuedConnection);
    }

    // 2. quit() 让事件循环处理完排队事件后退出
    m_pWorkerThread->quit();

    // 3. wait() 阻塞主线程直到 Worker 线程完全退出
    if (!m_pWorkerThread->wait(timeoutMs)) {
        qWarning() << "[ScreenShare] Worker thread blocked, force terminating";
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(1000);
    }

    // 4. 兜底清零：无论 Worker 如何退出，主线程状态复位
    m_pendingFrames.store(0, memory_order_release);
    m_frameCount = 0;
    m_skippedCount = 0;
}

// ========== 启动采集 ==========
void ScreenShare::slot_start()
{
    m_isRunning.store(true, memory_order_release);
    m_frameCount = 0;
    m_skippedCount = 0;
    m_pendingFrames.store(0, memory_order_release);

    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "resetCounters",
                                  Qt::QueuedConnection);
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "slot_requestKeyFrame",
                                  Qt::QueuedConnection);  // 强制 IDR，让远端重置的解码器能初始化
    }
    m_pCaptureTimer->start(1000 / SCREEN_FRAME_RATE);
}

// ========== 定时截屏（主线程）==========
void ScreenShare::slot_getScreenFrame()
{
    if (!m_isRunning.load(memory_order_acquire)) return;

    // 背压：编码器积压 ≥2 帧 → 跳过抓屏
    int pending = m_pendingFrames.load(memory_order_acquire);
    if (pending >= 2) {
        m_skippedCount++;
        return;
    }

    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return;

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) return;

    pixmap = pixmap.scaled(SCREEN_WIDTH, SCREEN_HEIGHT,
                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
    if (image.isNull()) return;
    image.setDevicePixelRatio(1.0);

    m_frameCount++;

    // 音视频同步：记录屏幕采集时间戳
    if (m_pCaptureMs && m_pClock) {
        m_pCaptureMs->store(m_pClock->elapsed(), memory_order_release);
    }

    Q_EMIT sig_localPreviewFrame(image);

    m_pendingFrames.fetch_add(1, memory_order_release);
    Q_EMIT sig_encodeFrame(image);
}

void ScreenShare::slot_frameDone()
{
    m_pendingFrames.fetch_sub(1, memory_order_release);
}

void ScreenShare::slot_requestKeyFrame()
{
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "slot_requestKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void ScreenShare::setBitrate(int bitrate)
{
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "setBitrate",
                                  Qt::QueuedConnection, Q_ARG(int, bitrate));
    }
}
