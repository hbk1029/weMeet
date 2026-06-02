#include "screen_share.h"
#include "tracelog.h"
#include <QGuiApplication>
#include <QScreen>
#include <QPixmap>
#include <QImage>
#include <QDebug>

ScreenShare::ScreenShare(QObject *parent) : QObject(parent),
    m_pCaptureTimer(nullptr), m_pWorkerThread(nullptr),
    m_pEncoderWorker(nullptr), m_frameCount(0)
{
    m_pCaptureTimer = new QTimer(this);
    connect(m_pCaptureTimer, &QTimer::timeout, this, &ScreenShare::slot_captureFrame);

    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("ScreenEncodeThread");

    m_pEncoderWorker = new EncodeWorker(SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_BITRATE,
                                         "main", SCREEN_FRAME_RATE,
                                         "stillimage", "superfast",
                                         &m_pendingFrames);
    m_pEncoderWorker->moveToThread(m_pWorkerThread);

    // 抓屏帧 → Worker
    connect(this, &ScreenShare::sig_frameForEncode,
            m_pEncoderWorker, &EncodeWorker::slot_receiveFrame,
            Qt::QueuedConnection);

    // Worker 编码输出 → 转发
    connect(m_pEncoderWorker, &EncodeWorker::sig_videoFrame,
            this, &ScreenShare::sig_videoFrame,
            Qt::QueuedConnection);

    connect(this, &ScreenShare::destroyed,
            m_pEncoderWorker, &QObject::deleteLater);
    connect(m_pWorkerThread, &QThread::finished,
            m_pEncoderWorker, &QObject::deleteLater);

    m_pWorkerThread->start();
}

ScreenShare::~ScreenShare()
{
    forceStop(3000);
}

// ========== 快速停止（主线程，非阻塞，用于按钮响应）==========
void ScreenShare::slot_stopCapture()
{
    m_isRunning.store(false, std::memory_order_release);
    m_pCaptureTimer->stop();
    m_pendingFrames.store(0, std::memory_order_release);

    // 异步通知 Worker 停止
    m_pWorkerThread->requestInterruption();
    QMetaObject::invokeMethod(m_pEncoderWorker, "slot_stop",
                              Qt::QueuedConnection);
}

// ========== 强制停止（阻塞清理，用于析构/重建前）==========
// quit() 后 Worker 事件循环会处理完排队的 slot_stop 再退出，天然同步
void ScreenShare::forceStop(int timeoutMs)
{
    m_isRunning.store(false, std::memory_order_release);
    m_pCaptureTimer->stop();
    m_pendingFrames.store(0, std::memory_order_release);

    if (!m_pWorkerThread || !m_pWorkerThread->isRunning()) return;

    // 1. 请求中断（Worker 线程内 isInterruptionRequested 返回 true）
    m_pWorkerThread->requestInterruption();

    // 2. 排队 slot_stop 到 Worker 事件循环（清空 FrameBuffer + 停定时器）
    QMetaObject::invokeMethod(m_pEncoderWorker, "slot_stop",
                              Qt::QueuedConnection);

    // 3. quit() 让事件循环处理完排队事件（含 slot_stop）后退出
    m_pWorkerThread->quit();

    // 4. wait() 阻塞主线程直到 Worker 线程完全退出
    if (!m_pWorkerThread->wait(timeoutMs)) {
        qWarning() << "[ScreenShare] Worker thread blocked, force terminating";
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(1000);
    }

    // 5. 兜底清零：无论 Worker 如何退出，主线程状态复位
    m_pendingFrames.store(0, std::memory_order_release);
    m_frameCount = 0;
    m_skippedCount = 0;
}

// ========== 启动采集 ==========
void ScreenShare::slot_startCapture()
{
    m_isRunning.store(true, std::memory_order_release);
    m_frameCount = 0;
    m_skippedCount = 0;
    m_pendingFrames.store(0, std::memory_order_release);

    QMetaObject::invokeMethod(m_pEncoderWorker, "slot_start",
                              Qt::QueuedConnection);
    m_pCaptureTimer->start(1000 / SCREEN_FRAME_RATE);
}

// ========== 定时截屏（主线程）==========
void ScreenShare::slot_captureFrame()
{
    if (!m_isRunning.load(std::memory_order_acquire)) return;

    // 背压①：编码器积压 ≥2 帧 → 跳过抓屏
    int pending = m_pendingFrames.load(std::memory_order_acquire);
    if (pending >= 2) {
        m_skippedCount++;
        if (m_skippedCount <= 3 || m_skippedCount % 30 == 0)
            TRACE("SCREEN_CAP SKIP enc #%d pending=%d", m_skippedCount, pending);
        return;
    }
    // 背压②：网络层低优队列积压 ≥2 帧 → 跳过抓屏（网络发不出去，源头刹车）
    if (m_pNetQueueDepth && m_pNetQueueDepth->load(std::memory_order_acquire) >= 2) {
        m_skippedCount++;
        if (m_skippedCount <= 3 || m_skippedCount % 30 == 0)
            TRACE("SCREEN_CAP SKIP net #%d netDepth=%d", m_skippedCount,
                  m_pNetQueueDepth->load(std::memory_order_acquire));
        return;
    }

    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) return;

    QPixmap pixmap = screen->grabWindow(0);
    if (pixmap.isNull()) return;

    QImage image = pixmap.toImage().convertToFormat(QImage::Format_RGB888);
    image = image.scaled(SCREEN_WIDTH, SCREEN_HEIGHT,
                         Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (image.isNull()) return;
    image.setDevicePixelRatio(1.0);

    m_frameCount++;
    if (m_frameCount <= 3 || m_frameCount % 30 == 0)
        TRACE("SCREEN_CAP frame=%d skipped=%d pending=%d",
              m_frameCount, m_skippedCount, pending);

    // 音视频同步：记录屏幕采集时间戳
    if (m_pCaptureMs && m_pClock) {
        m_pCaptureMs->store(m_pClock->elapsed(), std::memory_order_release);
    }

    Q_EMIT sig_localPreviewFrame(image);

    m_pendingFrames.fetch_add(1, std::memory_order_release);
    Q_EMIT sig_frameForEncode(image);
}

void ScreenShare::slot_requestKeyFrame()
{
    if (m_pEncoderWorker) {
        QMetaObject::invokeMethod(m_pEncoderWorker, "slot_requestKeyFrame",
                                  Qt::QueuedConnection);
    }
}

void ScreenShare::setBitrate(int bitrate)
{
    if (m_pEncoderWorker) {
        QMetaObject::invokeMethod(m_pEncoderWorker, "slot_setBitrate",
                                  Qt::QueuedConnection, Q_ARG(int, bitrate));
    }
}
