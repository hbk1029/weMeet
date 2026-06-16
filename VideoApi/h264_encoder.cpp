#include "h264_encoder.h"

#ifdef USE_H264

#include <cstdio>

extern "C" {
#include "libavutil/dict.h"
}

H264Encoder::H264Encoder(int width, int height, int bitrate, const char* profile, int fps,
                         const char* tune, const char* preset, QObject *parent)
    : QObject(parent)
    , m_pCodecCtx(nullptr)
    , m_pVideoFrame(nullptr)
    , m_pFrameBuffer(nullptr)
    , m_pSwsCtx(nullptr)
    , m_width(width)
    , m_height(height)
    , m_requestKeyFrame(false)
{
    AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        fprintf(stderr, "[H264] encoder not found, trying MPEG4 fallback\n");
        codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    }
    if (!codec) {
        fprintf(stderr, "[H264] no encoder available\n");
        return;
    }
    fprintf(stderr, "[H264] using encoder: %s %dx%d %dkbps %s/%s/%s\n",
            codec->name, width, height, bitrate/1000, preset, tune, profile);

    m_pCodecCtx = avcodec_alloc_context3(codec);
    if (!m_pCodecCtx) {
        fprintf(stderr, "[H264] Failed to alloc codec context\n");
        return;
    }

    m_pCodecCtx->bit_rate = bitrate;
    m_pCodecCtx->width = m_width;
    m_pCodecCtx->height = m_height;
    m_pCodecCtx->time_base = (AVRational){1, fps};
    m_pCodecCtx->pix_fmt = AV_PIX_FMT_YUV420P;
    m_pCodecCtx->gop_size = 12;
    m_pCodecCtx->max_b_frames = 0;
    m_pCodecCtx->thread_count = 0;
    m_pCodecCtx->flags2 |= AV_CODEC_FLAG2_LOCAL_HEADER;

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "preset", preset, 0);
    av_dict_set(&opts, "tune", tune, 0);
    av_dict_set(&opts, "profile", profile, 0);

    if (avcodec_open2(m_pCodecCtx, codec, &opts) < 0) {
        fprintf(stderr, "[H264] Failed to open codec\n");
        av_dict_free(&opts);
        return;
    }
    av_dict_free(&opts);

    // ---- 编码器输入帧（复用，不每帧 alloc/free）----
    m_pVideoFrame = av_frame_alloc();
    if (!m_pVideoFrame) {
        fprintf(stderr, "[H264] Failed to alloc frame\n");
        return;
    }
    m_pVideoFrame->format = m_pCodecCtx->pix_fmt;
    m_pVideoFrame->width = m_pCodecCtx->width;
    m_pVideoFrame->height = m_pCodecCtx->height;

    int frameSize = avpicture_get_size(AV_PIX_FMT_YUV420P, m_width, m_height);
    m_pFrameBuffer = (uint8_t*)av_malloc(frameSize);
    if (!m_pFrameBuffer) {
        fprintf(stderr, "[H264] Failed to alloc frame buffer\n");
        return;
    }
    avpicture_fill((AVPicture*)m_pVideoFrame, m_pFrameBuffer,
                   AV_PIX_FMT_YUV420P, m_width, m_height);

    // sws 上下文：RGB24 → YUV420P（SWS_BICUBIC 保证色度转换精度）
    m_pSwsCtx = sws_getContext(
        m_width, m_height, AV_PIX_FMT_RGB24,
        m_width, m_height, AV_PIX_FMT_YUV420P,
        SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        fprintf(stderr, "[H264] Failed to create sws context\n");
    }
}

H264Encoder::~H264Encoder()
{
    if (m_pSwsCtx) {
        sws_freeContext(m_pSwsCtx);
        m_pSwsCtx = nullptr;
    }
    if (m_pFrameBuffer) {
        av_free(m_pFrameBuffer);
        m_pFrameBuffer = nullptr;
    }
    if (m_pVideoFrame) {
        av_frame_free(&m_pVideoFrame);
    }
    if (m_pCodecCtx) {
        // 排空编码器内部缓冲帧
        avcodec_send_frame(m_pCodecCtx, nullptr);
        avcodec_free_context(&m_pCodecCtx);
    }
}

void H264Encoder::setBitrate(int bitrate)
{
    if (!m_pCodecCtx || bitrate <= 0) return;
    int oldRate = m_pCodecCtx->bit_rate;
    m_pCodecCtx->bit_rate = bitrate;
    m_pCodecCtx->rc_max_rate = bitrate;
    m_pCodecCtx->rc_buffer_size = bitrate;
    fprintf(stderr, "[H264] bitrate changed: %d → %d kbps\n",
            oldRate / 1000, bitrate / 1000);
    // 强制 IDR 确保新参数以关键帧开始生效
    slot_requestKeyFrame();
}

void H264Encoder::slot_requestKeyFrame()
{
    m_requestKeyFrame = true;
}

void H264Encoder::resetCounters()
{
    m_sendErrCount = 0;
    m_recvErrCount = 0;
    m_encodedFrameCount = 0;
}

void H264Encoder::slot_flush()
{
    if (!m_pCodecCtx) return;

    // 送入 nullptr 帧触发 FFmpeg 内部排空
    int ret = avcodec_send_frame(m_pCodecCtx, nullptr);
    if (ret < 0 && ret != AVERROR_EOF) {
        fprintf(stderr, "[H264] flush send_frame error: %d\n", ret);
        return;
    }

    // 收取所有残留编码包
    AVPacket pkt;
    av_init_packet(&pkt);
    pkt.data = nullptr;
    pkt.size = 0;

    while (avcodec_receive_packet(m_pCodecCtx, &pkt) == 0) {
        Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(pkt.data), pkt.size));
        av_packet_unref(&pkt);
    }
    av_packet_unref(&pkt);
}

// RAII 守卫：slot_encode 任何退出路径都自动 emit sig_frameDone（零遗漏）
namespace { struct FrameDoneGuard { H264Encoder* enc; ~FrameDoneGuard() { if (enc) Q_EMIT enc->sig_frameDone(); } }; }

void H264Encoder::slot_encode(QImage img)
{
    FrameDoneGuard guard{this};  // 退出时自动发射 sig_frameDone

    if (!m_pCodecCtx || !m_pVideoFrame || !m_pFrameBuffer || !m_pSwsCtx) {
        fprintf(stderr, "[H264] encoder not ready, dropping frame\n");
        return;
    }

    // ---- 防御：输入帧有效性校验 ----
    if (img.isNull()) {
        fprintf(stderr, "[H264] received null image\n");
        return;
    }
    if (img.width() != m_width || img.height() != m_height) {
        fprintf(stderr, "[H264] frame size mismatch: got %dx%d expected %dx%d\n",
                img.width(), img.height(), m_width, m_height);
        return;
    }

    // 确保 RGB888（与 FFmpeg AV_PIX_FMT_RGB24 内存布局一致，sws_scale 直接可用）
    if (img.format() != QImage::Format_RGB888) {
        img = img.convertToFormat(QImage::Format_RGB888);
    }

    // sws_scale：QImage.constBits() 直接作为 RGB 输入源，省掉了原先的 cvtColor BGR→RGB
    const uint8_t* srcData[1] = { img.constBits() };
    int srcStride[1] = { (int)img.bytesPerLine() };

    sws_scale(m_pSwsCtx, srcData, srcStride, 0, m_height,
              m_pVideoFrame->data, m_pVideoFrame->linesize);

    if (m_requestKeyFrame) {
        m_pVideoFrame->pict_type = AV_PICTURE_TYPE_I;
        m_requestKeyFrame = false;
    } else {
        m_pVideoFrame->pict_type = AV_PICTURE_TYPE_NONE;
    }

    // 送入编码器：若编码器内部缓冲满(EAGAIN)，先排空再重试，确保线程不因非致命错误退出
    int ret;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ret = avcodec_send_frame(m_pCodecCtx, m_pVideoFrame);
        if (ret == 0) break;  // 成功
        if (ret == AVERROR(EAGAIN)) {
            // 编码器满：先收取已编码包腾出空间，然后重试
            AVPacket drainPkt;
            av_init_packet(&drainPkt);
            drainPkt.data = nullptr;
            drainPkt.size = 0;
            while (avcodec_receive_packet(m_pCodecCtx, &drainPkt) == 0) {
                Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(drainPkt.data), drainPkt.size));
                av_packet_unref(&drainPkt);
            }
            av_packet_unref(&drainPkt);
            continue;  // 重试 send_frame
        }
        // 致命错误：记录并丢弃本帧
        m_sendErrCount++;
        if (m_sendErrCount <= 3)
            fprintf(stderr, "[H264] send_frame error: %d (attempt %d)\n", ret, attempt + 1);
        return;
    }
    if (ret != 0) return;  // 所有重试均失败
    // 发送成功后归零错误计数器，避免累计触发永久静默
    m_sendErrCount = 0;

    // 收取编码包（一个输入帧可能产生多个输出包）
    AVPacket pkt;
    av_init_packet(&pkt);
    pkt.data = nullptr;
    pkt.size = 0;

    while (true) {
        ret = avcodec_receive_packet(m_pCodecCtx, &pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            m_recvErrCount++;
            if (m_recvErrCount <= 3)
                fprintf(stderr, "[H264] receive_packet error: %d\n", ret);
            break;
        }
        // 成功收到包后归零接收错误计数器
        m_recvErrCount = 0;

        m_encodedFrameCount++;
        if (m_encodedFrameCount <= 3 || m_encodedFrameCount % 30 == 0)
            fprintf(stderr, "[H264] encoded frame #%d size=%d\n", m_encodedFrameCount, pkt.size);

        Q_EMIT sig_videoFrame(QByteArray(reinterpret_cast<const char*>(pkt.data), pkt.size));
        av_packet_unref(&pkt);
    }
    av_packet_unref(&pkt);  // 兜底
}

#endif // USE_H264
