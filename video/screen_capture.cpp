#include "screen_capture.h"
#include "simulcast_encoder.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QDebug>
#include <QMetaObject>

using namespace std;

// =========================================================================
// ScreenCaptureWorker — 工作线程：缩放/转换/编码
// =========================================================================

ScreenCaptureWorker::ScreenCaptureWorker(SimulcastEncoder* encoder,
                                         atomic<qint64>* pCapMs,
                                         QElapsedTimer* pClock,
                                         QObject* parent)
    : QObject(parent), m_pEncoder(encoder), m_pCaptureMs(pCapMs), m_pClock(pClock)
{
}

void ScreenCaptureWorker::slot_processFrame(QPixmap pixmap)
{
    // 记录采集时间戳（QElapsedTimer::elapsed() 线程安全）
    qint64 captureMs = 0;
    if (m_pCaptureMs && m_pClock) {
        captureMs = m_pClock->elapsed();
        m_pCaptureMs->store(captureMs, memory_order_release);
    }

    // 缩放→QImage→RGB888（纯 CPU，工作线程安全）
    pixmap = pixmap.scaled(ScreenCapture::SCREEN_WIDTH, ScreenCapture::SCREEN_HEIGHT,
                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
    if (image.isNull()) return;
    image.setDevicePixelRatio(1.0);

    // 预览帧回主线程
    Q_EMIT sig_previewReady(image);

    // 送入 SimulcastEncoder（内部通过 invokeMethod 跨线程到 VideoEncoder 线程）
    if (m_pEncoder) {
        m_pEncoder->slot_encodeFrameWithMs(image, captureMs);
    }
}

void ScreenCaptureWorker::slot_requestKeyFrame()
{
    if (m_pEncoder) m_pEncoder->slot_requestKeyFrame();
}

void ScreenCaptureWorker::slot_setBitrate(int bitrate)
{
    if (m_pEncoder) m_pEncoder->setLayerBitrate(1, bitrate);
}

// =========================================================================
// ScreenCapture — 主线程：只做 grabWindow，<1ms 返回
// =========================================================================

ScreenCapture::ScreenCapture(QObject *parent) : QObject(parent),
    m_pTimer(nullptr)
{
    // 创建工作线程 + Worker（持续复用）
    m_pWorkerThread = new QThread(this);
    m_pWorker = new ScreenCaptureWorker(nullptr, nullptr, nullptr);
    m_pWorker->moveToThread(m_pWorkerThread);

    // 主→工作：抓屏帧
    connect(this, &ScreenCapture::sig_frameForWorker,
            m_pWorker, &ScreenCaptureWorker::slot_processFrame,
            Qt::QueuedConnection);
    // 工作→主：预览帧
    connect(m_pWorker, &ScreenCaptureWorker::sig_previewReady,
            this, &ScreenCapture::sig_localPreviewFrame,
            Qt::QueuedConnection);

    m_pWorkerThread->start();

    // 抓屏定时器留在主线程（grabWindow 仅主线程合法）
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &ScreenCapture::slot_capture);
}

ScreenCapture::~ScreenCapture()
{
    closeAll(3000);
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
}

void ScreenCapture::slot_stop()
{
    TRACE("SCREEN stop: frames=%d skipped=%d", m_frameCount, m_skipCount);
    m_isRunning.store(false, memory_order_release);
    m_pTimer->stop();
}

void ScreenCapture::closeAll(int timeoutMs)
{
    m_isRunning.store(false, memory_order_release);
    m_pTimer->stop();
    m_frameCount = 0;
    m_skipCount = 0;
    Q_UNUSED(timeoutMs);
}

void ScreenCapture::slot_start()
{
    TRACE("SCREEN start: timer=%dms worker-thread", 1000 / SCREEN_FRAME_RATE);
    m_isRunning.store(true, memory_order_release);
    m_frameCount = 0;
    m_skipCount = 0;

    // 更新 worker 的编码器和时钟指针（复用同一 Worker 实例）
    m_pWorker->m_pEncoder    = m_pSimulcastEncoder;
    m_pWorker->m_pCaptureMs = m_pCaptureMs;
    m_pWorker->m_pClock      = m_pClock;

    m_pTimer->start(1000 / SCREEN_FRAME_RATE);
}

void ScreenCapture::slot_capture()
{
    if (!m_isRunning.load(memory_order_acquire)) return;

    // ═══ 主线程唯一操作：grabWindow ═══
    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return;

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) return;

    m_frameCount++;

    // 发往工作线程（缩放+转换+编码全在工作线程）
    Q_EMIT sig_frameForWorker(pixmap);

    if (m_frameCount % 50 == 0)
        TRACE("SCREEN cap #%d skip=%d", m_frameCount, m_skipCount);
}

void ScreenCapture::slot_requestKeyFrame()
{
    QMetaObject::invokeMethod(m_pWorker, "slot_requestKeyFrame",
                              Qt::QueuedConnection);
}

void ScreenCapture::setBitrate(int bitrate)
{
    QMetaObject::invokeMethod(m_pWorker, "slot_setBitrate",
                              Qt::QueuedConnection,
                              Q_ARG(int, bitrate));
}
