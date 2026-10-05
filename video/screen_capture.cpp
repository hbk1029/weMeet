#include "screen_capture.h"
#include "simulcast_encoder.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QDebug>
#include <QMetaObject>
#include <QPainter>
#include <QtMath>
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// =========================================================================
// ScreenCaptureWorker — 工作线程：缩放/转换/编码
// =========================================================================

ScreenCaptureWorker::ScreenCaptureWorker(QObject* parent)
    : QObject(parent), m_pEncoder(nullptr)
{
}

ScreenCaptureWorker::~ScreenCaptureWorker()
{
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    releaseNativeCapture();
#endif
}

void ScreenCaptureWorker::slot_processFrame(QPixmap pixmap, qint64 captureMs)
{
    // 缩放→QImage→RGB888（纯 CPU，工作线程安全）。v2 使用带黑边的
    // KeepAspectRatio，避免把 16:10/3:2 桌面强行拉成 16:9。
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    QImage source = pixmap.toImage();
    source.setDevicePixelRatio(1.0);
    QImage scaled = source.size() == m_targetSize
            ? source
            : source.scaled(m_targetSize, Qt::KeepAspectRatio,
                            Qt::FastTransformation);
    QImage image;
    if (scaled.size() == m_targetSize) {
        // Scale before the ARGB/RGB conversion. This avoids converting the
        // full 2560x1600 desktop and removes an extra full-frame paint pass.
        image = scaled.convertToFormat(QImage::Format_RGB888);
    } else {
        image = QImage(m_targetSize, QImage::Format_RGB888);
        image.fill(Qt::black);
        QPainter painter(&image);
        const QPoint origin((image.width() - scaled.width()) / 2,
                            (image.height() - scaled.height()) / 2);
        painter.drawImage(origin, scaled);
    }
#else
    pixmap = pixmap.scaled(ScreenCapture::SCREEN_WIDTH, ScreenCapture::SCREEN_HEIGHT,
                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
#endif
    processImage(image, captureMs);
}

void ScreenCaptureWorker::processImage(QImage image, qint64 captureMs)
{
    if (image.isNull()) {
        Q_EMIT sig_frameProcessed();
        return;
    }
    image.setDevicePixelRatio(1.0);

    ++m_frameCounter;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // Main-thread RGB->YUV preview conversion is intentionally capped at 5fps.
    // Recording receives the high-resolution implicitly-shared QImage without
    // a deep copy or color conversion.
    if ((m_frameCounter % 5) == 0) {
        const QImage preview = image.scaled(960, 600, Qt::KeepAspectRatio,
                                            Qt::FastTransformation);
        Q_EMIT sig_previewReady(preview);
    }
    if ((m_frameCounter % 2) == 0)
        Q_EMIT sig_recordingFrameReady(image);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    Q_EMIT sig_qualityReferenceFrame(image, captureMs);
#endif
#else
    Q_EMIT sig_previewReady(image);
#endif

    // 送入 SimulcastEncoder（内部通过 invokeMethod 跨线程到 VideoEncoder 线程）
    if (m_pEncoder) {
        m_pEncoder->slot_encodeFrameWithMs(image, captureMs);
    }
    Q_EMIT sig_frameProcessed();
}

#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
bool ScreenCaptureWorker::ensureNativeCapture()
{
    if (m_screenDc && m_memoryDc && m_bitmap && m_pixels) return true;

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    HDC memoryDc = CreateCompatibleDC(screenDc);
    if (!memoryDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = m_targetSize.width();
    info.bmiHeader.biHeight = -m_targetSize.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS,
                                      &pixels, nullptr, 0);
    if (!bitmap || !pixels) {
        if (bitmap) DeleteObject(bitmap);
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ previous = SelectObject(memoryDc, bitmap);
    SetStretchBltMode(memoryDc, COLORONCOLOR);
    m_screenDc = screenDc;
    m_memoryDc = memoryDc;
    m_bitmap = bitmap;
    m_previousBitmap = previous;
    m_pixels = pixels;
    TRACE("SCREEN native capture ready source=%dx%d target=%dx%d",
          GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
          m_targetSize.width(), m_targetSize.height());
    return true;
}

void ScreenCaptureWorker::releaseNativeCapture()
{
    HDC memoryDc = static_cast<HDC>(m_memoryDc);
    if (memoryDc && m_previousBitmap)
        SelectObject(memoryDc, static_cast<HGDIOBJ>(m_previousBitmap));
    if (m_bitmap) DeleteObject(static_cast<HGDIOBJ>(m_bitmap));
    if (memoryDc) DeleteDC(memoryDc);
    if (m_screenDc) ReleaseDC(nullptr, static_cast<HDC>(m_screenDc));
    m_screenDc = nullptr;
    m_memoryDc = nullptr;
    m_bitmap = nullptr;
    m_previousBitmap = nullptr;
    m_pixels = nullptr;
}

void ScreenCaptureWorker::slot_captureDesktop()
{
    if (!ensureNativeCapture()) {
        TRACE("SCREEN native capture init failed");
        Q_EMIT sig_frameProcessed();
        return;
    }

    const int sourceWidth = GetSystemMetrics(SM_CXSCREEN);
    const int sourceHeight = GetSystemMetrics(SM_CYSCREEN);
    const BOOL copied = StretchBlt(
        static_cast<HDC>(m_memoryDc), 0, 0,
        m_targetSize.width(), m_targetSize.height(),
        static_cast<HDC>(m_screenDc), 0, 0, sourceWidth, sourceHeight,
        SRCCOPY | CAPTUREBLT);
    if (!copied) {
        TRACE("SCREEN native capture failed error=%lu", GetLastError());
        Q_EMIT sig_frameProcessed();
        return;
    }

    const qint64 captureMs = m_pClock ? m_pClock->elapsed() : 0;
    if (m_pCaptureMs)
        m_pCaptureMs->store(captureMs, std::memory_order_release);
    QImage view(static_cast<uchar*>(m_pixels), m_targetSize.width(),
                m_targetSize.height(), m_targetSize.width() * 4,
                QImage::Format_ARGB32);
    processImage(view.convertToFormat(QImage::Format_RGB888), captureMs);
}
#endif

// =========================================================================
// ScreenCapture — 主线程：只做 grabWindow，<1ms 返回
// =========================================================================

ScreenCapture::ScreenCapture(QObject *parent) : QObject(parent),
    m_pTimer(nullptr)
{
    // 创建工作线程 + Worker（持续复用）
    m_pWorkerThread = new QThread(this);
    m_pWorker = new ScreenCaptureWorker();
    m_pWorker->moveToThread(m_pWorkerThread);

    // 主→工作：抓屏帧
    connect(this, &ScreenCapture::sig_frameForWorker,
            m_pWorker, &ScreenCaptureWorker::slot_processFrame,
            Qt::QueuedConnection);
#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    connect(this, &ScreenCapture::sig_captureRequested,
            m_pWorker, &ScreenCaptureWorker::slot_captureDesktop,
            Qt::QueuedConnection);
#endif
    // 工作→主：预览帧
    connect(m_pWorker, &ScreenCaptureWorker::sig_previewReady,
            this, &ScreenCapture::sig_localPreviewFrame,
            Qt::QueuedConnection);
    connect(m_pWorker, &ScreenCaptureWorker::sig_recordingFrameReady,
            this, &ScreenCapture::sig_recordingFrameReady,
            Qt::QueuedConnection);
    connect(m_pWorker, &ScreenCaptureWorker::sig_frameProcessed,
            this, [this]() { m_framePending.store(false, std::memory_order_release); },
            Qt::DirectConnection);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    connect(m_pWorker, &ScreenCaptureWorker::sig_qualityReferenceFrame,
            this, &ScreenCapture::sig_qualityReferenceFrame,
            Qt::QueuedConnection);
#endif

    connect(m_pWorkerThread, &QThread::finished,
            m_pWorker, &QObject::deleteLater);

    m_pWorkerThread->start();

    // 抓屏定时器留在主线程（grabWindow 仅主线程合法）
    m_pTimer = new QTimer(this);
    connect(m_pTimer, &QTimer::timeout, this, &ScreenCapture::slot_capture);
}

ScreenCapture::~ScreenCapture()
{
    closeAll();
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
}

void ScreenCapture::slot_stop()
{
    TRACE("SCREEN stop: frames=%d", m_frameCount);
    m_isRunning.store(false, std::memory_order_release);
    m_framePending.store(false, std::memory_order_release);
    m_pTimer->stop();
}

void ScreenCapture::closeAll()
{
    m_isRunning.store(false, std::memory_order_release);
    m_framePending.store(false, std::memory_order_release);
    m_pTimer->stop();
    m_frameCount = 0;
}

void ScreenCapture::slot_start()
{
    TRACE("SCREEN start: timer=%dms worker-thread", 1000 / SCREEN_FRAME_RATE);
    m_isRunning.store(true, std::memory_order_release);
    m_frameCount = 0;

    // 更新 worker 的编码器和时钟指针（复用同一 Worker 实例）
    m_pWorker->m_pEncoder    = m_pSimulcastEncoder;
    m_pWorker->m_pCaptureMs  = m_pCaptureMs;
    m_pWorker->m_pClock      = m_pClock;
    m_pWorker->m_targetSize  = m_targetSize;
    m_pWorker->m_frameCounter = 0;
    m_pTimer->setTimerType(Qt::PreciseTimer);
    m_framePending.store(false, std::memory_order_release);
    m_pTimer->start(1000 / SCREEN_FRAME_RATE);
}

void ScreenCapture::slot_capture()
{
    if (!m_isRunning.load(std::memory_order_acquire)) return;

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // At most one full-desktop pixmap may wait for the worker. If scaling or
    // H.264 submission is late, drop the stale capture opportunity instead of
    // building an unbounded queued-connection backlog.
    if (m_framePending.exchange(true, std::memory_order_acq_rel)) return;
#endif

#if defined(FEATURE_RTC_CAPTURE_PIPELINE_V2) && defined(Q_OS_WIN)
    // Native capture, scaling and RGB conversion all run on the worker. The
    // GUI thread only applies single-pending backpressure and queues a request.
    ++m_frameCount;
    Q_EMIT sig_captureRequested();
#else
    // ═══ 旧路径：主线程 grabWindow ═══
    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) {
        m_framePending.store(false, std::memory_order_release);
        return;
    }

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) {
        m_framePending.store(false, std::memory_order_release);
        return;
    }

    const qint64 captureMs = m_pClock ? m_pClock->elapsed() : 0;
    if (m_pCaptureMs)
        m_pCaptureMs->store(captureMs, std::memory_order_release);
    m_frameCount++;

    // 发往工作线程（缩放+转换+编码全在工作线程）
    Q_EMIT sig_frameForWorker(pixmap, captureMs);
#endif

    if (m_frameCount % 50 == 0)
        TRACE("SCREEN cap #%d", m_frameCount);
}

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
namespace {
QSize boundedPhysicalScreenSize(double fraction)
{
    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return fraction < 1.0 ? QSize(640, 360) : QSize(1280, 720);

    const QSize logical = screen->geometry().size();
    const qreal dpr = screen->devicePixelRatio();
    const QSize physical(qMax(2, qRound(logical.width() * dpr)),
                         qMax(2, qRound(logical.height() * dpr)));
    // 1600 logical pixels is the native desktop workspace on the current
    // 2560px/160% display. It preserves 16:10 and carries ~74% more pixels
    // than the old stretched 1280x720 path without overrunning software H.264.
    const double maxWidth = 1600.0 * fraction;
    const double maxHeight = 1000.0 * fraction;
    const double scale = qMin(1.0, qMin(maxWidth / physical.width(),
                                        maxHeight / physical.height()));
    int width = qMax(2, static_cast<int>(physical.width() * scale));
    int height = qMax(2, static_cast<int>(physical.height() * scale));
    width -= width % 2;
    height -= height % 2;
    return QSize(width, height);
}
}

QSize ScreenCapture::preferredHighSize()
{
    return boundedPhysicalScreenSize(1.0);
}

QSize ScreenCapture::preferredLowSize()
{
    return boundedPhysicalScreenSize(0.5);
}
#endif

