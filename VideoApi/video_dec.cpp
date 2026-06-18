#include "video_dec.h"
#include "tracelog.h"
#include <QDebug>

VideoDec::VideoDec(QObject *parent)
    : QObject(parent)
    , m_pWorkerThread(nullptr)
    , m_pDecCtx(nullptr)
    , m_pDecFrame(nullptr)
    , m_pSwsCtx(nullptr)
    , m_isDecoderReady(false)
    , m_lastWidth(0)
    , m_lastHeight(0)
{
    // 参考 threadworker 模式：创建线程 → moveToThread → 启动
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("VideoDecoderThread");
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();

    m_frameTimer.start();
    qDebug() << "[VideoDec] Worker 线程已启动";
}

VideoDec::~VideoDec()
{
    // 先停止 Worker 线程，确保不再访问 FFmpeg 资源
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
    // 线程停止后再释放解码器（避免 use-after-free）
    destroy();
    qDebug() << "[VideoDec] 已销毁";
}

void VideoDec::slot_decodePacket(QByteArray data, qint64 captureMs)
{
    // --- 环形缓冲入队（背压控制）---
    m_queueMutex.lock();
    if (m_packetQueue.size() >= MAX_QUEUE_SIZE) {
        m_packetQueue.removeFirst();
    }
    m_packetQueue.append({data, captureMs});
    m_queueMutex.unlock();
    processQueue();
}

void VideoDec::slot_reset()
{
    qDebug() << "[VideoDec] 完全重初始化解码器（切换视频源）";
    // 清空待解码队列
    m_queueMutex.lock();
    m_packetQueue.clear();
    m_queueMutex.unlock();
    // 重置帧率控制和计数器（避免跨流残留）
    m_frameTimer.start();
    m_lastFrameTime = 0;
    m_decodedCount = 0;
    m_errCount = 0;
    m_errCount2 = 0;
    // 完全释放并标记未就绪，下个关键帧到达时自动懒初始化
    destroy();
}

void VideoDec::processQueue()
{
    // 首次调用时懒初始化解码器
    if (!m_isDecoderReady) {
        if (!init()) {
            return;
        }
        m_isDecoderReady = true;
    }

    // 一次排空队列中所有待解码包，避免积压后集中渲染造成的"循环播放"效应
    while (true) {
        m_queueMutex.lock();
        if (m_packetQueue.isEmpty()) {
            m_queueMutex.unlock();
            return;
        }
        QueuedPacket item = m_packetQueue.takeFirst();
        m_queueMutex.unlock();

        if (item.data.size() <= 2) continue;

        // --- H.264 解码（栈上 AVPacket，零堆分配）---
        AVPacket pkt = {};
        pkt.data = (uint8_t*)item.data.constData();
        pkt.size = item.data.size();

        int ret = avcodec_send_packet(m_pDecCtx, &pkt);
        if (ret < 0) {
            m_errCount++;
            if (m_errCount <= 3)
                qDebug() << "[VideoDec] avcodec_send_packet 失败:" << ret;
            continue;
        }

        // 一次 send 可能产生多个 frame
        while (true) {
            ret = avcodec_receive_frame(m_pDecCtx, m_pDecFrame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                break;
            }
            if (ret < 0) {
                m_errCount2++;
                if (m_errCount2 <= 3)
                    qDebug() << "[VideoDec] avcodec_receive_frame 失败:" << ret;
                break;
            }

            // 非阻塞帧率控制：距上一帧不足 20ms 则跳过（每实例独立，不跨流干扰）
            qint64 now = m_frameTimer.elapsed();
            if (m_lastFrameTime != 0 && now - m_lastFrameTime < 20) continue;
            m_lastFrameTime = now;

            int width = m_pDecFrame->width;
            int height = m_pDecFrame->height;

            m_decodedCount++;
            if (m_decodedCount <= 3 || m_decodedCount % 30 == 0)
                qDebug() << "[VideoDec] 解码帧 #" << m_decodedCount
                         << width << "x" << height;

            // 确保 SwsContext 与当前帧尺寸匹配
            checkSwsContext(width, height, (AVPixelFormat)m_pDecFrame->format);

            if (!m_pSwsCtx) continue;

            // YUV → RGB32
            QImage rgbImage(width, height, QImage::Format_RGB32);
            uint8_t* dstData[1] = { rgbImage.bits() };
            int dstLinesize[1] = { (int)rgbImage.bytesPerLine() };

            sws_scale(m_pSwsCtx,
                      m_pDecFrame->data, m_pDecFrame->linesize,
                      0, height,
                      dstData, dstLinesize);

            // 发射解码图像到主线程（逐帧携带正确的采集时间戳）
            Q_EMIT sig_decodedFrame(rgbImage, item.captureMs);
        }
    }
}

bool VideoDec::init()
{
    AVCodec* pCodec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!pCodec) {
        qDebug() << "[VideoDec] H.264 解码器未找到";
        return false;
    }

    m_pDecCtx = avcodec_alloc_context3(pCodec);
    if (!m_pDecCtx) {
        qDebug() << "[VideoDec] avcodec_alloc_context3 失败";
        return false;
    }

    if (avcodec_open2(m_pDecCtx, pCodec, nullptr) < 0) {
        qDebug() << "[VideoDec] avcodec_open2 失败";
        destroy();
        return false;
    }

    m_pDecFrame = av_frame_alloc();
    if (!m_pDecFrame) {
        qDebug() << "[VideoDec] av_frame_alloc 失败";
        destroy();
        return false;
    }

    qDebug() << "[VideoDec] H.264 解码器初始化完成";
    return true;
}

void VideoDec::destroy()
{
    if (m_pSwsCtx) {
        sws_freeContext(m_pSwsCtx);
        m_pSwsCtx = nullptr;
    }
    m_lastWidth = 0;
    m_lastHeight = 0;
    if (m_pDecFrame) {
        av_frame_free(&m_pDecFrame);
        m_pDecFrame = nullptr;
    }
    if (m_pDecCtx) {
        avcodec_free_context(&m_pDecCtx);  // avcodec_free_context 内部已调用 avcodec_close
        m_pDecCtx = nullptr;
    }
    m_isDecoderReady = false;
}

void VideoDec::checkSwsContext(int width, int height, AVPixelFormat fmt)
{
    // 尺寸未变则跳过重建
    if (m_pSwsCtx && m_lastWidth == width && m_lastHeight == height) {
        return;
    }

    if (m_pSwsCtx) {
        sws_freeContext(m_pSwsCtx);
    }
    m_pSwsCtx = sws_getContext(width, height, fmt,
                               width, height, AV_PIX_FMT_RGB32,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        qDebug() << "[VideoDec] sws_getContext 失败";
    } else {
        m_lastWidth = width;
        m_lastHeight = height;
    }
}
