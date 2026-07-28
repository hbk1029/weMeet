#include "video_decoder.h"
#include "tracelog.h"
#include <QDebug>
#include <cstring>

VideoDecoder::VideoDecoder(QObject *parent) : QObject(parent) {}

bool VideoDecoder::init(int width, int height)
{
    (void)width; (void)height;  // YUV 直出无需预设尺寸，保留签名兼容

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
    m_wallClock.start();
    return true;
}

void VideoDecoder::destroy()
{
    if (m_pFrame)  { av_frame_free(&m_pFrame); }
    if (m_pDecoder) {
        avcodec_send_packet(m_pDecoder, nullptr);
        avcodec_free_context(&m_pDecoder);
    }
}

// 检查 H.264 Annex B 数据是否包含 IDR NAL (type=5)
static bool hasIdrNal(const QByteArray& data)
{
    for (int i = 0; i < data.size() - 4; ++i) {
        if ((unsigned char)data[i] == 0 && (unsigned char)data[i+1] == 0) {
            int start = 0;
            if ((unsigned char)data[i+2] == 1)
                start = i + 3;
            else if ((unsigned char)data[i+2] == 0 && (unsigned char)data[i+3] == 1)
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

void VideoDecoder::slot_decode(const QByteArray& data, qint64 captureMs)
{
    if (!m_pDecoder || !m_pFrame) return;

    // ── 第一步：等首个 IDR ──
    if (!m_hasIdr) {
        static int skipCount = 0;
        if (hasIdrNal(data)) {
            m_hasIdr = true;
            m_catchUp = false;
            m_catchUpDropCount = 0;
            m_lastCapMs = 0;
            m_lastWallMs = 0;
            skipCount = 0;
            TRACE("VIDEODEC got first IDR after %d skips, len=%d", skipCount, data.size());
        } else {
            if (++skipCount <= 5 || skipCount % 100 == 0)
                TRACE("VIDEODEC wait-IDR skip #%d len=%d", skipCount, data.size());
            return;
        }
    }

    // ── 第二步：追帧模式 ──
    qint64 nowMs = m_wallClock.elapsed();
    bool isIdr = hasIdrNal(data);

    if (m_catchUp) {
        if (isIdr) {
            m_catchUp = false;
            TRACE("VIDEODEC catch-up END: got IDR, dropped=%d frames", m_catchUpDropCount);
            m_catchUpDropCount = 0;
            m_lastCapMs = 0;
            m_lastWallMs = 0;
        } else {
            m_catchUpDropCount++;
            if (m_catchUpDropCount <= 5 || m_catchUpDropCount % 30 == 0)
                TRACE("VIDEODEC catch-up drop #%d capMs=%lld", m_catchUpDropCount, captureMs);
            return;
        }
    } else if (m_lastCapMs > 0 && m_lastWallMs > 0 && !isIdr) {
        qint64 capDelta  = captureMs - m_lastCapMs;
        qint64 wallDelta = nowMs - m_lastWallMs;
        if (capDelta - wallDelta > CATCHUP_LAG_MS) {
            m_catchUp = true;
            m_catchUpDropCount = 0;
            TRACE("VIDEODEC catch-up START: capDelta=%lld wallDelta=%lld lag=%lldms",
                  capDelta, wallDelta, capDelta - wallDelta);
            return;
        }
    }

    // ── 第三步：正常解码（YUV 直出，无颜色转换）──
    m_pendingCaptureMs = captureMs;

    AVPacket pkt = {};
    pkt.data = (uint8_t*)data.constData();
    pkt.size = data.size();
    if (avcodec_send_packet(m_pDecoder, &pkt) < 0) return;

    bool gotFrame = false;
    while (true) {
        int ret = avcodec_receive_frame(m_pDecoder, m_pFrame);
        if (ret == 0) {
            int w = m_pFrame->width, h = m_pFrame->height;
            static int diagCount = 0;
            if (++diagCount <= 3)
                TRACE("VIDEODEC YUV direct: %dx%d Y=%d U=%d V=%d",
                      w, h, w*h, (w/2)*(h/2), (w/2)*(h/2));
            Q_EMIT sig_decodedData(extractYuv(m_pFrame), w, h, m_pendingCaptureMs);
            av_frame_unref(m_pFrame);
            gotFrame = true;
        } else if (ret == AVERROR(EAGAIN)) {
            break;
        } else {
            return;
        }
    }

    // ── 第四步：更新追帧追踪 ──
    if (gotFrame) {
        m_lastCapMs  = captureMs;
        m_lastWallMs = nowMs;
    }
}

void VideoDecoder::slot_reset()
{
    if (m_pDecoder) {
        avcodec_send_packet(m_pDecoder, nullptr);
        while (true) {
            int ret = avcodec_receive_frame(m_pDecoder, m_pFrame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF || ret < 0)
                break;
            av_frame_unref(m_pFrame);
        }
        avcodec_flush_buffers(m_pDecoder);
    }
    m_hasIdr   = false;
    m_catchUp  = false;
    m_catchUpDropCount = 0;
    m_lastCapMs  = 0;
    m_lastWallMs = 0;
    TRACE("VIDEODEC reset: decoder flushed, state cleared");
}
