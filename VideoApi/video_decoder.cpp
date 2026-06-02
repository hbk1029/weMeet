#include "video_decoder.h"
#include "tracelog.h"
#include <QDebug>
#include <QDateTime>

VideoDecoder::VideoDecoder(QObject *parent)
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

    qDebug() << "[VideoDecoder] Worker 线程已启动";
}

VideoDecoder::~VideoDecoder()
{
    // 先停止 Worker 线程，确保不再访问 FFmpeg 资源
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
    // 线程停止后再释放解码器（避免 use-after-free）
    releaseH264Decoder();
    qDebug() << "[VideoDecoder] 已销毁";
}

// 主线程通过 QMetaObject::invokeMethod 跨线程调用此槽
void VideoDecoder::slot_decodePacket(QByteArray data)
{
    // TCP 降级路径，无采集时间戳
    slot_decodePacketTs(data, 0);
}

// 音视频同步：带采集时间戳的解码
void VideoDecoder::slot_decodePacketTs(QByteArray data, qint64 captureMs)
{
    // --- 环形缓冲入队（背压控制）---
    m_queueMutex.lock();
    if (m_packetQueue.size() >= MAX_QUEUE_SIZE) {
        // 队列满：丢弃最旧帧
        m_packetQueue.removeFirst();
    }
    m_packetQueue.append(data);
    m_queueMutex.unlock();
    // 存储最新帧的采集时间戳（processQueue 消费队列后在 emit 时使用）
    m_pendingCaptureMs = captureMs;
    processQueue();
}

void VideoDecoder::slot_flushDecoder()
{
    qDebug() << "[VideoDecoder] 完全重初始化解码器（切换视频源）";
    // 清空待解码队列
    m_queueMutex.lock();
    m_packetQueue.clear();
    m_queueMutex.unlock();
    // 重置帧率控制和计数器（避免跨流残留）
    m_lastFrameTime = 0;
    m_decodedCount = 0;
    m_errCount = 0;
    m_errCount2 = 0;
    // 完全释放并标记未就绪，下个关键帧到达时自动懒初始化
    releaseH264Decoder();
}

void VideoDecoder::processQueue()
{
    // 首次调用时懒初始化解码器
    if (!m_isDecoderReady) {
        if (!initH264Decoder()) {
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
        QByteArray data = m_packetQueue.takeFirst();
        m_queueMutex.unlock();

        if (data.size() <= 2) continue;

        // --- H.264 解码 ---
        AVPacket* pkt = av_packet_alloc();
        pkt->data = (uint8_t*)data.constData();
        pkt->size = data.size();

        int ret = avcodec_send_packet(m_pDecCtx, pkt);
        av_packet_free(&pkt);
        if (ret < 0) {
            m_errCount++;
            if (m_errCount <= 3)
                qDebug() << "[VideoDecoder] avcodec_send_packet 失败:" << ret;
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
                    qDebug() << "[VideoDecoder] avcodec_receive_frame 失败:" << ret;
                break;
            }

            // 非阻塞帧率控制：距上一帧不足 20ms 则跳过（每实例独立，不跨流干扰）
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (m_lastFrameTime != 0 && now - m_lastFrameTime < 20) continue;
            m_lastFrameTime = now;

            int width = m_pDecFrame->width;
            int height = m_pDecFrame->height;

            m_decodedCount++;
            if (m_decodedCount <= 3 || m_decodedCount % 30 == 0)
                qDebug() << "[VideoDecoder] 解码帧 #" << m_decodedCount
                         << width << "x" << height;

            // 确保 SwsContext 与当前帧尺寸匹配
            ensureSwsContext(width, height, (AVPixelFormat)m_pDecFrame->format);

            if (!m_pSwsCtx) continue;

            // YUV → RGB32
            QImage rgbImage(width, height, QImage::Format_RGB32);
            uint8_t* dstData[1] = { rgbImage.bits() };
            int dstLinesize[1] = { (int)rgbImage.bytesPerLine() };

            sws_scale(m_pSwsCtx,
                      m_pDecFrame->data, m_pDecFrame->linesize,
                      0, height,
                      dstData, dstLinesize);

            // 发射解码图像到主线程（QImage 隐式共享，跨线程安全）
            Q_EMIT sig_decodedImage(rgbImage, m_pendingCaptureMs);
        }
    }
}

bool VideoDecoder::initH264Decoder()
{
    AVCodec* pCodec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!pCodec) {
        qDebug() << "[VideoDecoder] H.264 解码器未找到";
        return false;
    }

    m_pDecCtx = avcodec_alloc_context3(pCodec);
    if (!m_pDecCtx) {
        qDebug() << "[VideoDecoder] avcodec_alloc_context3 失败";
        return false;
    }

    if (avcodec_open2(m_pDecCtx, pCodec, nullptr) < 0) {
        qDebug() << "[VideoDecoder] avcodec_open2 失败";
        releaseH264Decoder();
        return false;
    }

    m_pDecFrame = av_frame_alloc();
    if (!m_pDecFrame) {
        qDebug() << "[VideoDecoder] av_frame_alloc 失败";
        releaseH264Decoder();
        return false;
    }

    qDebug() << "[VideoDecoder] H.264 解码器初始化完成";
    return true;
}

void VideoDecoder::releaseH264Decoder()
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

void VideoDecoder::ensureSwsContext(int width, int height, AVPixelFormat fmt)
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
        qDebug() << "[VideoDecoder] sws_getContext 失败";
    } else {
        m_lastWidth = width;
        m_lastHeight = height;
    }
}
