#include "encode_worker.h"
#include "tracelog.h"
#include <QThread>
#include <QDebug>
#include <memory>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

EncodeWorker::EncodeWorker(int width, int height, int bitrate,
                            const char* profile, int fps,
                            const char* tune, const char* preset,
                            std::atomic<int>* pendingFrames,
                            QObject *parent)
    : QObject(parent), m_width(width), m_height(height),
      m_pPendingFrames(pendingFrames)
{
    m_pEncoder = new H264Encoder(width, height, bitrate, profile, fps,
                                  tune, preset, this);
    connect(m_pEncoder, &H264Encoder::sig_encodedPacket, this,
            [this](const char* data, int len) {
        Q_EMIT sig_videoFrame(QByteArray(data, len));
    });

    m_pFrameBuffer = new FrameBuffer(3);
    m_pConsumeTimer = new QTimer(this);
    connect(m_pConsumeTimer, &QTimer::timeout, this, &EncodeWorker::slot_consumeFrame);
}

EncodeWorker::~EncodeWorker()
{
    m_isRunning.store(false, std::memory_order_release);
    if (m_pConsumeTimer) m_pConsumeTimer->stop();
}

void EncodeWorker::slot_start()
{
    m_frameCount = 0;
    if (m_pEncoder) m_pEncoder->resetCounters();
    m_isRunning.store(true, std::memory_order_release);
    m_pConsumeTimer->start(1000 / SCREEN_FRAME_RATE);
}

void EncodeWorker::slot_stop()
{
    m_isRunning.store(false, std::memory_order_release);
    m_pConsumeTimer->stop();
    m_pFrameBuffer->clear();
    m_frameCount = 0;

    // 排空编码器内部缓冲（残留帧发送完，干净退出）
    if (m_pEncoder) m_pEncoder->slot_flush();

    Q_EMIT sig_stopped();
}

// 主线程投递抓屏帧。RAII 背压守卫保证 pendingFrames 在任何退出路径必然递减。
void EncodeWorker::slot_receiveFrame(QImage img)
{
    // ---- RAII 背压守卫：无论 return/异常/正常结束，递减必然执行 ----
    std::shared_ptr<void> pendingGuard(nullptr, [this](void*) {
        if (m_pPendingFrames) m_pPendingFrames->fetch_sub(1, std::memory_order_release);
    });

    // 停止态直接丢弃
    if (!m_isRunning.load(std::memory_order_acquire)) return;

    // 空图像保护
    if (img.isNull()) {
        qWarning() << "[EncodeWorker] received null QImage, dropping";
        return;
    }

    // 分辨率校验：不匹配则安全缩放
    if (img.width() != m_width || img.height() != m_height) {
        qWarning() << "[EncodeWorker] resolution mismatch: got"
                   << img.width() << "x" << img.height()
                   << "expected" << m_width << "x" << m_height << "- rescaling";
        img = img.scaled(m_width, m_height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    // 主动深拷贝到自管理缓冲区，彻底解耦 QImage 生命周期
    QImage rgbImg = img.convertToFormat(QImage::Format_RGB888);
    if (rgbImg.isNull()) {
        qWarning() << "[EncodeWorker] convertToFormat failed, dropping";
        return;
    }

    int dataSize = rgbImg.sizeInBytes();
    QByteArray ownedData(reinterpret_cast<const char*>(rgbImg.constBits()), dataSize);

    cv::Mat matRgb(rgbImg.height(), rgbImg.width(), CV_8UC3,
                   ownedData.data(), static_cast<size_t>(rgbImg.bytesPerLine()));
    cv::Mat frameBGR;
    cv::cvtColor(matRgb, frameBGR, cv::COLOR_RGB2BGR);

    if (frameBGR.empty()) {
        qWarning() << "[EncodeWorker] cvtColor produced empty mat, dropping";
        return;
    }

    // 深拷贝 BGR 数据到 FrameBuffer
    QByteArray bgrData(reinterpret_cast<const char*>(frameBGR.data),
                        static_cast<int>(frameBGR.total() * frameBGR.elemSize()));
    m_frameCount++;
    m_pFrameBuffer->push(bgrData, m_frameCount);

    // RAII 守卫在此自动释放 pendingGuard（调用 deleter → fetch_sub(1)）
    // ↓ 推送后立即触发编码，不等定时器（减少最多 125ms 延迟）
    slot_consumeFrame();
}

void EncodeWorker::slot_consumeFrame()
{
    // 检查停止标志（slot_stop 已通过 QueuedConnection 投递到事件循环）
    if (!m_isRunning.load(std::memory_order_acquire)) return;

    // 检查线程中断请求（forceStop 的 requestInterruption 标记）
    if (QThread::currentThread()->isInterruptionRequested()) {
        m_isRunning.store(false, std::memory_order_release);
        return;
    }

    QByteArray frameData;
    int64_t pts;
    if (!m_pFrameBuffer->popLatest(frameData, pts)) return;

    // 读取帧后再次检查停止标志（避免处理已过期的帧）
    if (!m_isRunning.load(std::memory_order_acquire)) return;

    int expectedSize = m_height * m_width * 3;
    if (frameData.size() < expectedSize) {
        qWarning() << "[EncodeWorker] frameData size mismatch:" << frameData.size()
                   << "<" << expectedSize << "- dropping";
        return;
    }

    cv::Mat frameBGR(m_height, m_width, CV_8UC3,
                      const_cast<char*>(frameData.constData()));
    if (frameBGR.empty()) return;

    m_pEncoder->setPts(pts);
    m_pEncoder->slot_encode(frameBGR);
}

void EncodeWorker::slot_requestKeyFrame()
{
    if (m_pEncoder) m_pEncoder->slot_requestKeyFrame();
}

void EncodeWorker::slot_setBitrate(int bitrate)
{
    if (m_pEncoder) m_pEncoder->setBitrate(bitrate);
}
