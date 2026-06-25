#include "screen_capture.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QPixmap>
#include <QDebug>

using namespace std;

ScreenCapture::ScreenCapture(QObject *parent) : QObject(parent),
    m_pTimer(nullptr), m_pWorkerThread(nullptr)
{
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &ScreenCapture::slot_capture);

    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("ScreenEncodeThread");

    m_pVideoEncoder = make_unique<VideoEnc>(SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_BITRATE,
                                            "main", SCREEN_FRAME_RATE,
                                            "zerolatency", "superfast", nullptr);
    m_pVideoEncoder->moveToThread(m_pWorkerThread);

    connect(this, &ScreenCapture::sig_encodeFrame,
            m_pVideoEncoder.get(), &VideoEnc::slot_encode);
    connect(m_pVideoEncoder.get(), &VideoEnc::sig_frameDone,
            this, &ScreenCapture::slot_frameDone);
    connect(m_pVideoEncoder.get(), &VideoEnc::sig_videoFrame,
            this, &ScreenCapture::sig_videoFrame);

    m_pWorkerThread->start();
}

ScreenCapture::~ScreenCapture()
{
    closeAll(3000);
    // 编码器在 Worker 线程，由 closeAll 排队 deleteLater
    // release() 放弃 unique_ptr 所有权，Qt 事件循环负责最终释放
    if (m_pVideoEncoder) {
        m_pVideoEncoder->deleteLater();
        (void) m_pVideoEncoder.release();
    }
}

void ScreenCapture::slot_stop()
{
    TRACE("SCREEN stop: frames=%d skipped=%d pending=%d",
          m_frameCount, m_skipCount, m_pendingCount.load());
    m_isRunning.store(false, memory_order_release);
    m_pTimer->stop();
    m_pendingCount.store(0, memory_order_release);

    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), &VideoEnc::slot_flush,
                                  Qt::QueuedConnection);
    }
}

void ScreenCapture::closeAll(int timeoutMs)
{
    m_isRunning.store(false, memory_order_release);
    m_pTimer->stop();
    m_pendingCount.store(0, memory_order_release);

    if (!m_pWorkerThread || !m_pWorkerThread->isRunning()) return;

    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), &VideoEnc::slot_flush,
                                  Qt::QueuedConnection);
    }

    m_pWorkerThread->quit();

    if (!m_pWorkerThread->wait(timeoutMs)) {
        qWarning() << "[ScreenCapture] Worker thread blocked, force terminating";
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(1000);
    }

    m_pendingCount.store(0, memory_order_release);
    m_frameCount = 0;
    m_skipCount = 0;
}

void ScreenCapture::slot_start()
{
    TRACE("SCREEN start: timer=%dms width=%d height=%d",
          1000 / SCREEN_FRAME_RATE, SCREEN_WIDTH, SCREEN_HEIGHT);
    m_isRunning.store(true, memory_order_release);
    m_frameCount = 0;
    m_skipCount = 0;
    m_pendingCount.store(0, memory_order_release);

    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), &VideoEnc::slot_resetStats,
                                  Qt::QueuedConnection);
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), &VideoEnc::slot_requestKeyFrame,
                                  Qt::QueuedConnection);
    }
    m_pTimer->start(1000 / SCREEN_FRAME_RATE);
}

void ScreenCapture::slot_capture()
{
    if (!m_isRunning.load(memory_order_acquire)) return;

    if (m_pendingCount.load(memory_order_acquire) >= 2) {
        m_skipCount++;
        return;
    }

    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return;

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) return;

    // GPU 加速缩放 → 编码器期望的分辨率（QPixmap::scaled 走硬件路径）
    pixmap = pixmap.scaled(SCREEN_WIDTH, SCREEN_HEIGHT,
                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
    if (image.isNull()) return;
    image.setDevicePixelRatio(1.0);

    m_frameCount++;

    if (m_pCaptureMs && m_pClock) {
        m_pCaptureMs->store(m_pClock->elapsed(), memory_order_release);
    }

    Q_EMIT sig_localPreviewFrame(image);

    m_pendingCount.fetch_add(1, memory_order_release);
    Q_EMIT sig_encodeFrame(image);

    if (m_frameCount % 50 == 0)
        TRACE("SCREEN cap #%d pending=%d skip=%d",
              m_frameCount, m_pendingCount.load(), m_skipCount);
}

void ScreenCapture::slot_frameDone()
{
    m_pendingCount.fetch_sub(1, memory_order_release);
}

void ScreenCapture::slot_requestKeyFrame()
{
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), &VideoEnc::slot_requestKeyFrame,
                                  Qt::QueuedConnection);
    }
}

void ScreenCapture::setBitrate(int bitrate)
{
    if (m_pVideoEncoder) {
        QMetaObject::invokeMethod(m_pVideoEncoder.get(), "setBitrate",
                                  Qt::QueuedConnection, Q_ARG(int, bitrate));
    }
}
