#include "screen_capture.h"
#include "renderer.h"
#include "simulcast_encoder.h"
#include "common/trace_log.h"

#include <QDebug>
#include <QGuiApplication>
#include <QMetaObject>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QtMath>

ScreenCaptureWorker::ScreenCaptureWorker(QObject* parent)
    : QObject(parent), m_pEncoder(nullptr)
{
}

void ScreenCaptureWorker::slot_processFrame(QImage source, qint64 captureMs)
{
    if (source.isNull()) {
        Q_EMIT sig_frameProcessed();
        return;
    }
    source.setDevicePixelRatio(1.0);
    QImage scaled = source.size() == m_targetSize
            ? source
            : source.scaled(m_targetSize, Qt::KeepAspectRatio,
                            Qt::FastTransformation);
    QImage image;
    if (scaled.size() == m_targetSize) {
        image = scaled.convertToFormat(QImage::Format_RGB888);
    } else {
        image = QImage(m_targetSize, QImage::Format_RGB888);
        image.fill(Qt::black);
        QPainter painter(&image);
        const QPoint origin((image.width() - scaled.width()) / 2,
                            (image.height() - scaled.height()) / 2);
        painter.drawImage(origin, scaled);
    }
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

    // 1. 工作线程直接生成偶数宽高 YUV420P 预览帧，全帧率(15fps)无阻塞送主线程渲染
    QImage preview = (image.width() > 1280 || image.height() > 800)
            ? image.scaled(1280, 800, Qt::KeepAspectRatio, Qt::FastTransformation)
            : image;
    const int pw = preview.width() & ~1;
    const int ph = preview.height() & ~1;
    if (pw >= 2 && ph >= 2) {
        YuvFrame yuv = Renderer::fromQImage(preview);
        Q_EMIT sig_previewYuvReady(yuv, pw, ph);
    }

    // 2. 全帧率输出给本地录制快照
    Q_EMIT sig_recordingFrameReady(image);

    // 3. 送 Simulcast 编码器
    if (m_pEncoder) {
        m_pEncoder->encodeFrame(image, captureMs);
    }
    Q_EMIT sig_frameProcessed();
}

ScreenCapture::ScreenCapture(QObject* parent)
    : QObject(parent)
{
    m_pWorkerThread = new QThread(this);
    m_pWorker = new ScreenCaptureWorker();
    m_pWorker->moveToThread(m_pWorkerThread);

    connect(this, &ScreenCapture::sig_capturedFrame,
            m_pWorker, &ScreenCaptureWorker::slot_processFrame,
            Qt::QueuedConnection);
    connect(m_pWorker, &ScreenCaptureWorker::sig_previewYuvReady, this,
            [this](YuvFrame yuv, int w, int h) {
        if (m_isRunning) {
            Q_EMIT sig_localPreviewYuv(std::move(yuv), w, h);
        }
    }, Qt::QueuedConnection);
    connect(m_pWorker, &ScreenCaptureWorker::sig_recordingFrameReady, this,
            [this](QImage img) {
        if (m_isRunning) {
            Q_EMIT sig_recordingFrameReady(std::move(img));
        }
    }, Qt::QueuedConnection);
    connect(m_pWorker, &ScreenCaptureWorker::sig_frameProcessed,
            this, [this]() { m_framePending.store(false, std::memory_order_release); },
            Qt::DirectConnection);
    connect(m_pWorkerThread, &QThread::finished,
            m_pWorker, &QObject::deleteLater);

    m_pWorkerThread->start();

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
    TRACE("SCREEN start: timer=%dms target=%dx%d worker-thread",
          1000 / SCREEN_FRAME_RATE, m_targetSize.width(), m_targetSize.height());
    m_isRunning.store(true, std::memory_order_release);
    m_frameCount = 0;

    m_pWorker->m_pEncoder     = m_pSimulcastEncoder;
    m_pWorker->m_targetSize   = m_targetSize;
    m_pWorker->m_frameCounter = 0;
    m_pTimer->setTimerType(Qt::PreciseTimer);
    m_framePending.store(false, std::memory_order_release);
    m_pTimer->start(1000 / SCREEN_FRAME_RATE);
}

void ScreenCapture::slot_capture()
{
    if (!m_isRunning.load(std::memory_order_acquire)) return;
    if (m_framePending.exchange(true, std::memory_order_acq_rel)) return;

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

    // QPixmap 仅在主线程安全，在此转为值语义 QImage 再跨线程投递
    QImage source = pixmap.toImage();
    if (source.isNull()) {
        m_framePending.store(false, std::memory_order_release);
        return;
    }

    const qint64 captureMs = m_pClock ? m_pClock->elapsed() : 0;
    m_frameCount++;

    Q_EMIT sig_capturedFrame(source, captureMs);

    if (m_frameCount % 50 == 0) {
        TRACE("SCREEN cap #%d", m_frameCount);
    }
}

namespace {
QSize boundedPhysicalScreenSize(double fraction)
{
    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return fraction < 1.0 ? QSize(640, 360) : QSize(1280, 720);

    const QSize logical = screen->geometry().size();
    const qreal dpr = screen->devicePixelRatio();
    const QSize physical(qMax(16, qRound(logical.width() * dpr)),
                         qMax(16, qRound(logical.height() * dpr)));
    const double maxWidth = 1600.0 * fraction;
    const double maxHeight = 1000.0 * fraction;
    const double scale = qMin(1.0, qMin(maxWidth / physical.width(),
                                        maxHeight / physical.height()));
    // 对齐至 8 的倍数：保证 YUV420P 的 Y 宽与 UV 宽均为 4 字节对齐且兼容 H.264 宏块
    int width = qMax(16, static_cast<int>(physical.width() * scale));
    int height = qMax(16, static_cast<int>(physical.height() * scale));
    width -= width % 8;
    height -= height % 8;
    return QSize(width, height);
}
}  // namespace

QSize ScreenCapture::preferredHighSize()
{
    return boundedPhysicalScreenSize(1.0);
}

QSize ScreenCapture::preferredLowSize()
{
    return boundedPhysicalScreenSize(0.5);
}
