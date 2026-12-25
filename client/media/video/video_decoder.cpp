#include "video_decoder.h"
#include "common/trace_log.h"
#include <QDebug>
#include <cstring>

// 检查 H.264 Annex B 数据是否包含 IDR 关键帧 (NAL type=5)
static bool hasKeyFrame(const QByteArray& data)
{
    for (int i = 0; i < data.size() - 4; ++i) {
        if ((unsigned char)data[i] == 0 && (unsigned char)data[i + 1] == 0) {
            int start = 0;
            if ((unsigned char)data[i + 2] == 1)
                start = i + 3;
            else if ((unsigned char)data[i + 2] == 0 && (unsigned char)data[i + 3] == 1)
                start = i + 4;
            if (start > 0 && start < data.size()) {
                int nalType = (unsigned char)data[start] & 0x1F;
                if (nalType == 5) return true;
                i = start;  // 跳过当前 NAL 负载，避免逐字节扫描码流数据
            }
        }
    }
    return false;
}

// 从 AVFrame 逐行提取 YUV420P 三平面（linesize 可能 > width，去填充）
static YuvFrame extractYuv(AVFrame* frm)
{
    int w = frm->width, h = frm->height;
    YuvFrame yuv;

    yuv.y.resize(w * h);
    for (int row = 0; row < h; row++)
        memcpy(yuv.y.data() + row * w,
               frm->data[0] + row * frm->linesize[0], w);

    int uvW = w / 2, uvH = h / 2;
    yuv.u.resize(uvW * uvH);
    for (int row = 0; row < uvH; row++)
        memcpy(yuv.u.data() + row * uvW,
               frm->data[1] + row * frm->linesize[1], uvW);

    yuv.v.resize(uvW * uvH);
    for (int row = 0; row < uvH; row++)
        memcpy(yuv.v.data() + row * uvW,
               frm->data[2] + row * frm->linesize[2], uvW);

    return yuv;
}

VideoDecoder::VideoDecoder(QObject *parent) : QObject(parent) {}

VideoDecoder::~VideoDecoder()
{
    destroy();
}

bool VideoDecoder::init()
{
    AVCodec* type = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!type) { qWarning() << "找不到H264解码器"; return false; }
    m_pDecoder = avcodec_alloc_context3(type);
    if (!m_pDecoder) { qWarning() << "创建H264解码器失败"; return false; }
    m_pDecoder->thread_count = 1;
    m_pDecoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(m_pDecoder, type, nullptr) < 0) {
        qWarning() << "打开H264解码器失败"; return false;
    }
    m_pFrame = av_frame_alloc();

    m_needKeyFrame = true;
    m_running = true;
    m_pDecodeThread = QThread::create([this]() { decodeLoop(); });
    m_pDecodeThread->setObjectName("VideoDecodeThread");
    m_pDecodeThread->start();
    return true;
}

void VideoDecoder::destroy()
{
    if (m_pDecodeThread) {
        {
            QMutexLocker lock(&m_mutex);
            m_running = false;
            m_queue.clear();
        }
        m_cond.wakeOne();
        m_pDecodeThread->wait(3000);
        delete m_pDecodeThread;
        m_pDecodeThread = nullptr;
    }
    destroyCodec();
}

void VideoDecoder::destroyCodec()
{
    if (m_pFrame)   { av_frame_free(&m_pFrame); }
    if (m_pDecoder) { avcodec_free_context(&m_pDecoder); }
    m_needKeyFrame = true;
}

void VideoDecoder::pushPacket(const QByteArray& data, qint64 captureMs,
                              unsigned int ssrc)
{
    QMutexLocker lock(&m_mutex);
    if (!m_running) return;

    // 队列背压：积压满 MAX_QUEUE_SIZE 帧时清空旧包，等下一帧关键帧重新起解
    if (m_queue.size() >= MAX_QUEUE_SIZE) {
        m_queue.clear();
        m_needKeyFrame = true;
        TRACE("VIDEODEC queue full (%d), cleared and waiting keyframe", MAX_QUEUE_SIZE);
    }

    // 等关键帧期间直接丢弃非关键帧，不入队不唤醒
    if (m_needKeyFrame) {
        if (!hasKeyFrame(data)) return;
        m_needKeyFrame = false;
    }

    m_queue.enqueue({data, captureMs, ssrc});
    m_cond.wakeOne();
}

void VideoDecoder::decodeLoop()
{
    while (true) {
        EncodedPacket pkt;
        {
            QMutexLocker lock(&m_mutex);
            while (m_running && m_queue.isEmpty()) {
                m_cond.wait(&m_mutex);
            }
            if (!m_running) return;
            pkt = m_queue.dequeue();
        }

        QMutexLocker codecLock(&m_codecMutex);
        decodePacket(pkt);
    }
}

void VideoDecoder::decodePacket(const EncodedPacket& pkt)
{
    if (!m_pDecoder || !m_pFrame) return;

    AVPacket avPkt = {};
    avPkt.data = reinterpret_cast<uint8_t*>(const_cast<char*>(pkt.data.constData()));
    avPkt.size = pkt.data.size();
    if (avcodec_send_packet(m_pDecoder, &avPkt) < 0) return;

    while (avcodec_receive_frame(m_pDecoder, m_pFrame) == 0) {
        Q_EMIT sig_decodedData(extractYuv(m_pFrame),
                               m_pFrame->width, m_pFrame->height,
                               pkt.captureMs, pkt.ssrc);
        av_frame_unref(m_pFrame);
    }
}

void VideoDecoder::reset()
{
    {
        QMutexLocker lock(&m_mutex);
        m_queue.clear();
        m_needKeyFrame = true;
    }
    QMutexLocker codecLock(&m_codecMutex);
    if (m_pDecoder) {
        avcodec_flush_buffers(m_pDecoder);
    }
    TRACE("VIDEODEC reset: queue cleared, decoder flushed");
}
