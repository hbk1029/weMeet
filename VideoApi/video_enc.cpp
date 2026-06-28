#include "video_enc.h"
#include <QDebug>

extern "C" {
#include "libavutil/dict.h"
}

VideoEnc::VideoEnc(int width, int height, int bitrate, const char* profile, int fps,
                   const char* tune, const char* preset, QObject *parent)
    : QObject(parent)
    , m_width(width)
    , m_height(height)
{
    AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        qWarning() << "[H264] encoder not found, trying MPEG4 fallback";
        codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    }
    if (!codec) {
        qWarning() << "[H264] no encoder available";
        return;
    }
    qDebug() << "[H264] using encoder:" << codec->name << width << "x" << height
             << bitrate/1000 << "kbps" << preset << tune << profile;

    m_pCodec = avcodec_alloc_context3(codec);
    if (!m_pCodec) {
        qWarning() << "[H264] Failed to alloc codec context";
        return;
    }

    m_pCodec->bit_rate = bitrate;
    m_pCodec->width    = m_width;
    m_pCodec->height   = m_height;
    m_pCodec->time_base    = (AVRational){1, fps};
    m_pCodec->pix_fmt      = AV_PIX_FMT_YUV420P;
    m_pCodec->gop_size     = fps;
    m_pCodec->max_b_frames = 0;
    m_pCodec->thread_count = 0;
    m_pCodec->color_range  = AVCOL_RANGE_JPEG;  // full-range YUV，避免亮部暗部裁切

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "preset", preset, 0);
    av_dict_set(&opts, "tune", tune, 0);
    av_dict_set(&opts, "profile", profile, 0);

    if (avcodec_open2(m_pCodec, codec, &opts) < 0) {
        qWarning() << "[H264] Failed to open codec";
        av_dict_free(&opts);
        return;
    }
    av_dict_free(&opts);

    m_pFrame = av_frame_alloc();
    if (!m_pFrame) {
        qWarning() << "[H264] Failed to alloc frame";
        return;
    }
    m_pFrame->format = m_pCodec->pix_fmt;
    m_pFrame->width  = m_pCodec->width;
    m_pFrame->height = m_pCodec->height;

    int frameSize = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, m_width, m_height, 1);
    m_pFrameBuffer = (uint8_t*)av_malloc(frameSize);
    if (!m_pFrameBuffer) {
        qWarning() << "[H264] Failed to alloc frame buffer";
        return;
    }
    av_image_fill_arrays(m_pFrame->data, m_pFrame->linesize,
                         m_pFrameBuffer, AV_PIX_FMT_YUV420P, m_width, m_height, 1);

    m_pScaler = sws_getContext(
        m_width, m_height, AV_PIX_FMT_RGB24,
        m_width, m_height, AV_PIX_FMT_YUV420P,
        SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pScaler) {
        qWarning() << "[H264] Failed to create sws context";
    } else {
        // 全范围 YUV 输出：RGB(0-255)→YUV(0-255)，避免编码后偏暗偏色
        sws_setColorspaceDetails(m_pScaler,
            sws_getCoefficients(SWS_CS_DEFAULT), 0,  // src: 全范围 RGB
            sws_getCoefficients(SWS_CS_DEFAULT), 1,  // dst: 全范围 YUV
            0, 1 << 16, 1 << 16);
    }
}

VideoEnc::~VideoEnc()
{
    if (m_pScaler) {
        sws_freeContext(m_pScaler);
        m_pScaler = nullptr;
    }
    if (m_pFrameBuffer) {
        av_free(m_pFrameBuffer);
        m_pFrameBuffer = nullptr;
    }
    if (m_pFrame) {
        av_frame_free(&m_pFrame);
    }
    if (m_pCodec) {
        avcodec_send_frame(m_pCodec, nullptr);
        avcodec_free_context(&m_pCodec);
    }
}

void VideoEnc::setBitrate(int bitrate)
{
    if (!m_pCodec || bitrate <= 0) return;
    int oldRate = m_pCodec->bit_rate;
    m_pCodec->bit_rate      = bitrate;
    m_pCodec->rc_max_rate   = bitrate;
    m_pCodec->rc_buffer_size = bitrate;
    qDebug() << "[H264] bitrate changed:" << oldRate/1000 << "→" << bitrate/1000 << "kbps";
    slot_requestKeyFrame();
}

void VideoEnc::slot_requestKeyFrame()
{
    m_requestKeyFrame = true;
}

void VideoEnc::slot_resetStats()
{
    m_errSend    = 0;
    m_errReceive = 0;
}

void VideoEnc::slot_flush()
{
    if (!m_pCodec) return;

    AVPacket pkt = {};
    while (avcodec_receive_packet(m_pCodec, &pkt) == 0) {
        Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(pkt.data), pkt.size));
        av_packet_unref(&pkt);
    }
    av_packet_unref(&pkt);
    avcodec_flush_buffers(m_pCodec);
}

namespace { struct FrameDoneGuard { VideoEnc* enc; ~FrameDoneGuard() { if (enc) Q_EMIT enc->sig_frameDone(); } }; }

void VideoEnc::slot_encode(QImage img)
{
    FrameDoneGuard guard{this};

    if (!m_pCodec || !m_pFrame || !m_pFrameBuffer || !m_pScaler) {
        qDebug() << "[H264] encoder not ready, dropping frame";
        return;
    }

    if (img.isNull()) {
        qDebug() << "[H264] received null image";
        return;
    }
    if (img.width() != m_width || img.height() != m_height) {
        qDebug() << "[H264] frame size mismatch: got" << img.width() << "x" << img.height()
                 << "expected" << m_width << "x" << m_height;
        return;
    }

    if (img.format() != QImage::Format_RGB888) {
        img = img.convertToFormat(QImage::Format_RGB888);
    }

    const uint8_t* srcData[1]   = { img.constBits() };
    int            srcStride[1] = { img.bytesPerLine() };

    sws_scale(m_pScaler, srcData, srcStride, 0, m_height,
              m_pFrame->data, m_pFrame->linesize);

    m_pFrame->pict_type = m_requestKeyFrame ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    m_requestKeyFrame = false;

    int ret;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ret = avcodec_send_frame(m_pCodec, m_pFrame);
        if (ret == 0) break;
        if (ret == AVERROR(EAGAIN)) {
            AVPacket drainPkt = {};
            while (avcodec_receive_packet(m_pCodec, &drainPkt) == 0) {
                Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(drainPkt.data), drainPkt.size));
                av_packet_unref(&drainPkt);
            }
            av_packet_unref(&drainPkt);
            continue;
        }
        m_errSend++;
        if (m_errSend <= 3)
            qWarning() << "[H264] send_frame error:" << ret << "(attempt" << attempt + 1 << ")";
        return;
    }
    if (ret != 0) return;

    AVPacket pkt = {};
    while (true) {
        ret = avcodec_receive_packet(m_pCodec, &pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            m_errReceive++;
            if (m_errReceive <= 3)
                qWarning() << "[H264] receive_packet error:" << ret;
            break;
        }
        Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(pkt.data), pkt.size));
        av_packet_unref(&pkt);
    }
    av_packet_unref(&pkt);
    m_encCount++;
    if (m_encCount % 50 == 0)
        qDebug() << "[H264] encode" << m_encCount << "frames errSend=" << m_errSend << "errRecv=" << m_errReceive;
}
