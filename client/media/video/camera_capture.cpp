#include "camera_capture.h"
#include "simulcast_encoder.h"
#include "common/trace_log.h"

#include <QCameraInfo>
#include <QCameraViewfinderSettings>
#include <QDateTime>
#include <QDebug>

CameraVideoSurface::CameraVideoSurface(QObject* parent)
    : QAbstractVideoSurface(parent)
{
    m_rateTimer.start();
}

QList<QVideoFrame::PixelFormat> CameraVideoSurface::supportedPixelFormats(
    QAbstractVideoBuffer::HandleType handleType) const
{
    if (handleType != QAbstractVideoBuffer::NoHandle) {
        return {};
    }
    return {
        QVideoFrame::Format_ARGB32,
        QVideoFrame::Format_ARGB32_Premultiplied,
        QVideoFrame::Format_RGB32,
        QVideoFrame::Format_RGB24,
        QVideoFrame::Format_BGRA32,
        QVideoFrame::Format_BGRA32_Premultiplied,
        QVideoFrame::Format_BGR32,
        QVideoFrame::Format_NV12,
        QVideoFrame::Format_UYVY,
        QVideoFrame::Format_YUYV,
        QVideoFrame::Format_YUV420P
    };
}

bool CameraVideoSurface::present(const QVideoFrame& frame)
{
    if (!frame.isValid()) {
        return false;
    }

    // 限频到 ~30fps（预留 6ms 抖动容限，避免 30fps 原生摄像头因 33.3ms 抖动被隔帧丢弃降成 15fps）
    const qint64 minIntervalNs = (1000000000LL / CameraCapture::FRAME_RATE) - 6000000LL;
    if (m_loggedRawFormat && m_rateTimer.nsecsElapsed() < minIntervalNs) {
        return true;
    }
    m_rateTimer.restart();

    QVideoFrame clone(frame);
    QImage img = clone.image();
    if (img.isNull()) {
        return false;
    }

    if (!m_loggedRawFormat) {
        m_loggedRawFormat = true;
        TRACE("CAMERA raw frame=%dx%d vfFmt=%d imgFmt=%d",
              img.width(), img.height(),
              static_cast<int>(frame.pixelFormat()),
              static_cast<int>(img.format()));
    }

    // 等比居中裁剪后再缩放为 640×480，避免 macOS 16:9 宽屏摄像头画面被压扁变形
    if (img.width() != CameraCapture::IMAGE_WIDTH ||
        img.height() != CameraCapture::IMAGE_HEIGHT) {
        const int srcW = img.width();
        const int srcH = img.height();
        const int targetW = CameraCapture::IMAGE_WIDTH;
        const int targetH = CameraCapture::IMAGE_HEIGHT;

        if (srcW * targetH > srcH * targetW) {
            // 源画面更宽（如 1280×720 → 960×720），左右居中裁剪
            const int cropW = qMax(2, (srcH * targetW) / targetH);
            const int cropX = (srcW - cropW) / 2;
            img = img.copy(cropX, 0, cropW, srcH);
        } else if (srcW * targetH < srcH * targetW) {
            // 源画面更高，上下居中裁剪
            const int cropH = qMax(2, (srcW * targetH) / targetW);
            const int cropY = (srcH - cropH) / 2;
            img = img.copy(0, cropY, srcW, cropH);
        }
        img = img.scaled(targetW, targetH,
                         Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    if (img.format() != QImage::Format_RGB888) {
        img = img.convertToFormat(QImage::Format_RGB888);
    }

    Q_EMIT sig_frameReady(img);
    return true;
}

CameraCapture::CameraCapture(QObject* parent)
    : QObject(parent)
{
}

CameraCapture::~CameraCapture()
{
    destroy();
}

bool CameraCapture::init()
{
    if (m_pCamera) {
        return false;
    }

    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (cameras.isEmpty()) {
        TRACE("CAMERA init FAILED: no camera device found");
        return false;
    }

    m_pCamera = new QCamera(QCameraInfo::defaultCamera(), this);
    m_pSurface = new CameraVideoSurface(this);

    // 请求 macOS 原生 1280×720 420v 管线且不强锁最低帧率，让 Apple Silicon ISP 自动曝光与白平衡工作在正常态；
    // 采集到帧后在 present() 内等比居中裁剪并平滑缩放到 640×480 发送。
    QCameraViewfinderSettings settings;
    settings.setResolution(1280, 720);
    settings.setMaximumFrameRate(FRAME_RATE);
    m_pCamera->setViewfinderSettings(settings);
    m_pCamera->setViewfinder(m_pSurface);

    connect(m_pSurface, &CameraVideoSurface::sig_frameReady, this,
            [this](const QImage& image) {
        const qint64 captureMs = m_pClock ? m_pClock->elapsed() : 0;

        static int captureCount = 0;
        if (++captureCount <= 3 || captureCount % 60 == 0) {
            TRACE("CAP_TS #%d capMs=%lld wallMs=%lld avfoundation",
                  captureCount, captureMs, QDateTime::currentMSecsSinceEpoch());
        }

        if (m_pSimulcastEncoder) {
            m_pSimulcastEncoder->encodeFrame(image, captureMs);
        }
        // 全帧率输出本地预览与录制源帧（不再 5 抽 1）
        Q_EMIT sig_localPreviewFrame(image);
    });

    m_pCamera->start();
    TRACE("CAMERA init OK: device=%s target=%dx%d@%d",
          QCameraInfo::defaultCamera().description().toUtf8().constData(),
          IMAGE_WIDTH, IMAGE_HEIGHT, FRAME_RATE);
    return true;
}

void CameraCapture::destroy()
{
    if (m_pCamera) {
        m_pCamera->stop();
        m_pCamera->unload();
        delete m_pCamera;
        m_pCamera = nullptr;
    }
    if (m_pSurface) {
        delete m_pSurface;
        m_pSurface = nullptr;
    }
}
