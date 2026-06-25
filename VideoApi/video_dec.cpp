#include "video_dec.h"
#include "tracelog.h"
#include <QDebug>

VideoDec::VideoDec(QObject *parent)
    : QObject(parent)
{
    m_pWorkerThread = new QThread(this);
    m_pWorkerThread->setObjectName("VideoDecoderThread");
    this->moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();

    m_frameTimer.start();
    qDebug() << "[VideoDec] Worker 线程已启动";
}

VideoDec::~VideoDec()
{
    if (m_pWorkerThread) {
        m_pWorkerThread->quit();
        m_pWorkerThread->wait(3000);
    }
    destroy();
    qDebug() << "[VideoDec] 已销毁";
}

void VideoDec::slot_decode(QByteArray data, qint64 captureMs)
{
    m_queueMutex.lock();
    if (m_packetQueue.size() >= maxQueueSize) {
        m_packetQueue.removeFirst();
    }
    m_packetQueue.append({data, captureMs});
    m_queueMutex.unlock();
    slot_process();
}

void VideoDec::slot_reset()
{
    qDebug() << "[VideoDec] 完全重置解码器（切换视频源）";
    m_queueMutex.lock();
    m_packetQueue.clear();
    m_queueMutex.unlock();
    m_frameTimer.start();
    m_lastFrameTime = 0;
    m_frameCount = 0;
    m_errSend = 0;
    m_errReceive = 0;
    destroy();
}

void VideoDec::slot_process()
{
    if (!m_isReady) {
        if (!init()) return;
        m_isReady = true;
    }

    while (true) {
        QueuedPacket item;
        {
            QMutexLocker lock(&m_queueMutex);
            if (m_packetQueue.isEmpty()) return;
            item = m_packetQueue.takeFirst();
        }

        if (item.data.size() <= 2) continue;

        AVPacket pkt = {};
        pkt.data = (uint8_t*)item.data.constData();
        pkt.size = item.data.size();

        int ret = avcodec_send_packet(m_pCodec, &pkt);
        if (ret < 0) {
            m_errSend++;
            if (m_errSend <= 3)
                qDebug() << "[VideoDec] avcodec_send_packet 失败:" << ret;
            continue;
        }

        while (true) {
            ret = avcodec_receive_frame(m_pCodec, m_pFrame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) {
                m_errReceive++;
                if (m_errReceive <= 3)
                    qDebug() << "[VideoDec] avcodec_receive_frame 失败:" << ret;
                break;
            }

            qint64 now = m_frameTimer.elapsed();
            if (m_lastFrameTime != 0 && now - m_lastFrameTime < 20) continue;
            m_lastFrameTime = now;

            int width  = m_pFrame->width;
            int height = m_pFrame->height;

            m_frameCount++;
            if (m_frameCount <= 3 || m_frameCount % 30 == 0)
                qDebug() << "[VideoDec] 解码帧 #" << m_frameCount
                         << width << "x" << height;

            ensureScaler(width, height, (AVPixelFormat)m_pFrame->format);
            if (!m_pSwsCtx) continue;

            QImage img(width, height, QImage::Format_RGB32);
            uint8_t* dstData[1]     = { img.bits() };
            int      dstLinesize[1] = { img.bytesPerLine() };

            sws_scale(m_pSwsCtx,
                      m_pFrame->data, m_pFrame->linesize,
                      0, height,
                      dstData, dstLinesize);

            Q_EMIT sig_decodedFrame(img, item.captureMs);
        }
    }
}

bool VideoDec::init()
{
    AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
        qDebug() << "[VideoDec] H.264 解码器未找到";
        return false;
    }

    m_pCodec = avcodec_alloc_context3(codec);
    if (!m_pCodec) {
        qDebug() << "[VideoDec] avcodec_alloc_context3 失败";
        return false;
    }

    if (avcodec_open2(m_pCodec, codec, nullptr) < 0) {
        qDebug() << "[VideoDec] avcodec_open2 失败";
        destroy();
        return false;
    }

    m_pFrame = av_frame_alloc();
    if (!m_pFrame) {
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
    if (m_pFrame) {
        av_frame_free(&m_pFrame);
    }
    if (m_pCodec) {
        avcodec_free_context(&m_pCodec);
    }
    m_isReady = false;
}

void VideoDec::ensureScaler(int width, int height, AVPixelFormat fmt)
{
    if (m_pSwsCtx && m_lastWidth == width && m_lastHeight == height) return;

    if (m_pSwsCtx) sws_freeContext(m_pSwsCtx);

    m_pSwsCtx = sws_getContext(width, height, fmt,
                               width, height, AV_PIX_FMT_RGB32,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        qDebug() << "[VideoDec] sws_getContext 失败";
    } else {
        m_lastWidth  = width;
        m_lastHeight = height;
    }
}
