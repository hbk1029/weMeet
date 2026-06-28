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
                TRACE("VIDEO_DEC 解码帧 #%d %dx%d", m_frameCount, width, height);

            // 从 AVFrame 逐行拷贝 YUV420P 三层（去掉 linesize 填充，产紧密打包数据）
            YuvFrame yuv;
            int halfW = width / 2, halfH = height / 2;
            yuv.y.resize(width * height);
            yuv.u.resize(halfW * halfH);
            yuv.v.resize(halfW * halfH);
            for (int row = 0; row < height; row++)
                memcpy(yuv.y.data() + row * width,
                       m_pFrame->data[0] + row * m_pFrame->linesize[0], width);
            for (int row = 0; row < halfH; row++)
                memcpy(yuv.u.data() + row * halfW,
                       m_pFrame->data[1] + row * m_pFrame->linesize[1], halfW);
            for (int row = 0; row < halfH; row++)
                memcpy(yuv.v.data() + row * halfW,
                       m_pFrame->data[2] + row * m_pFrame->linesize[2], halfW);

            Q_EMIT sig_decodedFrame(yuv, width, height, item.captureMs);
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
    if (m_pFrame) {
        av_frame_free(&m_pFrame);
    }
    if (m_pCodec) {
        avcodec_free_context(&m_pCodec);
    }
    m_isReady = false;
}

