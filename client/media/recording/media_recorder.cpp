#include "media_recorder.h"
#include "common/trace_log.h"
#include <QDebug>
#include <QFont>
#include <QFontMetrics>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>

// ─── 构造/析构 ───────────────────────────────────────────────

MediaRecorder::MediaRecorder(QObject *parent)
    : QObject(parent)
{
    m_pRecorderThread = std::make_unique<QThread>();
    m_pRecorderThread->setObjectName("RecorderThread");
    moveToThread(m_pRecorderThread.get());
    m_pRecorderThread->start();

    TRACE("MEDIA_REC 已创建, RecorderThread 已启动");

    m_pPacket = av_packet_alloc();
    if (!m_pPacket) {
        qFatal("[MediaRecorder] av_packet_alloc 失败");
    }
}

MediaRecorder::~MediaRecorder()
{
    qDebug() << "[MediaRecorder] 析构, isRecording=" << (m_isRecording.load() ? 1 : 0);

    if (m_isRecording.load()) {
        stop();
    }

    m_pRecorderThread->quit();
    if (!m_pRecorderThread->wait(3000)) {
        qDebug() << "[MediaRecorder] RecorderThread 超时, 强制终止";
        m_pRecorderThread->terminate();
        m_pRecorderThread->wait(2000);
    }
    m_pRecorderThread.reset();

    closeMp4();
    if (m_pPacket) { av_packet_free(&m_pPacket); m_pPacket = nullptr; }
}

// ─── 公开接口（主线程调用，QueuedConnection 转发）─────────────────

void MediaRecorder::start(const QString &filePath, int width, int height, int fps)
{
    QMetaObject::invokeMethod(this, "slot_start",
                              Qt::QueuedConnection,
                              Q_ARG(QString, filePath),
                              Q_ARG(int, width),
                              Q_ARG(int, height),
                              Q_ARG(int, fps));
}

void MediaRecorder::stop()
{
    QMetaObject::invokeMethod(this, "slot_stop",
                              Qt::BlockingQueuedConnection);
}

void MediaRecorder::pushAudio(const QByteArray &pcmData)
{
    if (!m_isRecording.load()) return;
    QMetaObject::invokeMethod(this, "slot_encodeAudio",
                              Qt::QueuedConnection,
                              Q_ARG(QByteArray, pcmData));
}

void MediaRecorder::pushVideo(const VideoSnapshot &snapshot)
{
    if (!m_isRecording.load()) return;
    {
        QMutexLocker locker(&m_cacheMutex);
        m_cachedSnapshot = snapshot;
        if (m_hasCachedSnapshot) return;
        m_hasCachedSnapshot = true;
    }
    QMetaObject::invokeMethod(this, "slot_encodeVideo", Qt::QueuedConnection);
}

// ─── RecorderThread 槽 ────────────────────────────────────────

void MediaRecorder::slot_start(const QString &filePath, int width, int height, int fps)
{
    m_recWidth = width & ~1;
    m_recHeight = height & ~1;
    m_recFps = qMax(1, fps);
    m_filePath = filePath;
    m_audioBuffer.clear();
    m_nextAudioPts = 0;
    m_lastVideoPts = -1;
    m_writeErrCount = 0;
    m_videoFrameCount = 0;

    if (!openMp4(filePath)) { closeMp4(); return; }
    if (!openAudio()) { closeMp4(); return; }
    if (!openVideo()) { closeMp4(); return; }

    AVDictionary *muxOpts = nullptr;
    av_dict_set(&muxOpts, "movflags", "faststart", 0);
    int ret = avformat_write_header(m_pFormat, &muxOpts);
    av_dict_free(&muxOpts);
    if (ret < 0) {
        TRACE("MEDIA_REC avformat_write_header 失败: %d", ret);
        closeMp4();
        return;
    }
    m_hasHeader = true;
    m_recordClock.start();
    m_isRecording.store(true);
    Q_EMIT sig_recordingStart();
}

void MediaRecorder::slot_stop()
{
    if (!m_isRecording.load()) return;

    m_isRecording.store(false);
    {
        QMutexLocker locker(&m_cacheMutex);
        m_cachedSnapshot.clear();
        m_hasCachedSnapshot = false;
    }
    flush();
    closeMp4();

    TRACE("MEDIA_REC 录制已停止: frames=%d path=%s",
          m_videoFrameCount, m_filePath.toUtf8().constData());
    Q_EMIT sig_recordingStop();
}

void MediaRecorder::slot_encodeAudio(QByteArray pcmData)
{
    if (!m_isRecording.load() || pcmData.size() < INPUT_FRAME_BYTES) return;

    m_audioBuffer.append(pcmData.constData(), INPUT_FRAME_BYTES);

    while (m_audioBuffer.size() >= ENCODE_FRAME_BYTES) {
        const int16_t *pcm = reinterpret_cast<const int16_t*>(m_audioBuffer.constData());
        if (!encodeAudioFrame(pcm)) break;
        m_audioBuffer.remove(0, ENCODE_FRAME_BYTES);
    }
}

void MediaRecorder::slot_encodeVideo()
{
    VideoSnapshot snapshot;
    {
        QMutexLocker locker(&m_cacheMutex);
        snapshot.swap(m_cachedSnapshot);
        m_hasCachedSnapshot = false;
    }
    if (!m_isRecording.load()) return;

    encodeVideoFrame(renderSnapshot(snapshot));
}

// ─── 内部：渲染与编码 ─────────────────────────────────────────

namespace {
// 有限量程 BT.601 YUV420P → RGB24 QImage（仅在 RecorderThread 拼图时执行，不阻塞主线程）
QImage yuvToQImage(const YuvFrame &yuv, int w, int h)
{
    const int evenW = w & ~1;
    const int evenH = h & ~1;
    if (evenW <= 0 || evenH <= 0) return {};
    const int uvW = evenW / 2;
    const int uvH = evenH / 2;
    if (yuv.y.size() < evenW * evenH || yuv.u.size() < uvW * uvH || yuv.v.size() < uvW * uvH)
        return {};

    QImage rgb(evenW, evenH, QImage::Format_RGB888);
    const uchar *Y = reinterpret_cast<const uchar*>(yuv.y.constData());
    const uchar *U = reinterpret_cast<const uchar*>(yuv.u.constData());
    const uchar *V = reinterpret_cast<const uchar*>(yuv.v.constData());

    for (int row = 0; row < evenH; row++) {
        uchar *dst = rgb.scanLine(row);
        const int uvRow = row >> 1;
        for (int col = 0; col < evenW; col++) {
            const int y = Y[row * evenW + col];
            const int u = U[uvRow * uvW + (col >> 1)] - 128;
            const int v = V[uvRow * uvW + (col >> 1)] - 128;

            const int c = y - 16;
            const int r = (298 * c + 409 * v + 128) >> 8;
            const int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
            const int b = (298 * c + 516 * u + 128) >> 8;

            dst[col * 3 + 0] = (r < 0) ? 0 : (r > 255) ? 255 : static_cast<uchar>(r);
            dst[col * 3 + 1] = (g < 0) ? 0 : (g > 255) ? 255 : static_cast<uchar>(g);
            dst[col * 3 + 2] = (b < 0) ? 0 : (b > 255) ? 255 : static_cast<uchar>(b);
        }
    }
    return rgb;
}

void drawVideoBlock(QPainter &painter, const VideoBlock &block)
{
    painter.save();

    if (block.radius > 0) {
        QPainterPath clipPath;
        clipPath.addRoundedRect(block.rect, block.radius, block.radius);
        painter.setClipPath(clipPath);
    } else {
        painter.setClipRect(block.rect);
    }

    const QImage img = !block.frame.image.isNull()
        ? block.frame.image
        : yuvToQImage(block.frame.yuv, block.frame.yuvWidth, block.frame.yuvHeight);
    if (!img.isNull()) {
        const Qt::AspectRatioMode mode = block.cover
            ? Qt::KeepAspectRatioByExpanding
            : Qt::KeepAspectRatio;
        const QSize scaledSize = img.size().scaled(block.rect.size(), mode);
        const QRect drawRect(block.rect.x() + (block.rect.width() - scaledSize.width()) / 2,
                             block.rect.y() + (block.rect.height() - scaledSize.height()) / 2,
                             scaledSize.width(), scaledSize.height());
        painter.drawImage(drawRect, img);
    }

    if (!block.label.isEmpty()) {
        QFont labelFont;
        labelFont.setPixelSize(13);
        labelFont.setWeight(QFont::Medium);
        painter.setFont(labelFont);
        const QFontMetrics fm(labelFont);

        const int padX = 10;
        const int pillH = 24;
        const int textW = fm.horizontalAdvance(block.label);
        const int pillW = qMin(block.rect.width() - 16, textW + padX * 2);
        const QRect pillRect(block.rect.x() + 10,
                             block.rect.bottom() - pillH - 10,
                             pillW, pillH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 150));
        painter.drawRoundedRect(pillRect, 6, 6);
        painter.setPen(Qt::white);
        painter.drawText(pillRect.adjusted(padX, 0, -padX, 0),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         fm.elidedText(block.label, Qt::ElideRight, pillW - padX * 2));
    }

    if (block.radius > 0) {
        painter.setClipping(false);
        painter.setPen(QPen(QColor(255, 255, 255, 28), 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(block.rect.adjusted(0, 0, -1, -1), block.radius, block.radius);
    }

    painter.restore();
}
}  // namespace

QImage MediaRecorder::renderSnapshot(const VideoSnapshot &snapshot) const
{
    QImage image(m_recWidth, m_recHeight, QImage::Format_RGB32);
    image.fill(QColor(17, 19, 28));

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    for (const auto &block : snapshot) {
        if (block.rect.isValid()) {
            drawVideoBlock(painter, block);
        }
    }
    painter.end();
    return image;
}

bool MediaRecorder::encodeAudioFrame(const int16_t *pcm)
{
    if (av_frame_make_writable(m_pAudioFrame) < 0) {
        return false;
    }
    m_pAudioFrame->nb_samples = ENCODE_SAMPLES;

    const uint8_t *srcPlanes[1] = { reinterpret_cast<const uint8_t*>(pcm) };
    int converted = swr_convert(m_pResampler, m_pAudioFrame->data, ENCODE_SAMPLES,
                                srcPlanes, ENCODE_SAMPLES);
    if (converted < 0) {
        TRACE("MEDIA_REC swr_convert 错误: %d", converted);
        return true;
    }

    m_pAudioFrame->pts = m_nextAudioPts;
    m_nextAudioPts += ENCODE_SAMPLES;

    int ret = avcodec_send_frame(m_pAudioEncoder, m_pAudioFrame);
    if (ret < 0) {
        TRACE("MEDIA_REC 音频 send_frame 错误: %d", ret);
        return false;
    }

    writeEncodedPackets(m_pAudioEncoder, m_pAudioStream);
    return true;
}

void MediaRecorder::encodeVideoFrame(const QImage &image)
{
    // 多线程 H.264 编码器可能仍持有上一帧的缓冲区引用，写像素前必须确保帧缓冲区可写
    if (av_frame_make_writable(m_pVideoFrame) < 0) {
        TRACE("MEDIA_REC av_frame_make_writable(video) 失败");
        return;
    }

    const uint8_t *srcData[1] = { image.constBits() };
    int srcStride[1] = { image.bytesPerLine() };

    sws_scale(m_pScaler, srcData, srcStride, 0, m_recHeight,
              m_pVideoFrame->data, m_pVideoFrame->linesize);

    const qint64 elapsedMs = m_recordClock.elapsed();
    qint64 videoPts = (elapsedMs * m_recFps + 500) / 1000;
    if (videoPts <= m_lastVideoPts) videoPts = m_lastVideoPts + 1;
    m_pVideoFrame->pts = videoPts;
    m_lastVideoPts = videoPts;
    ++m_videoFrameCount;

    int ret = avcodec_send_frame(m_pVideoEncoder, m_pVideoFrame);
    if (ret < 0 && ret != AVERROR(EAGAIN)) {
        TRACE("MEDIA_REC 视频 send_frame 错误: %d", ret);
        return;
    }

    writeEncodedPackets(m_pVideoEncoder, m_pVideoStream);
}

// ─── 内部：MP4 混流初始化 ─────────────────────────────────────

bool MediaRecorder::openMp4(const QString &filePath)
{
    int ret = avformat_alloc_output_context2(&m_pFormat, nullptr, "mp4",
                                             filePath.toUtf8().constData());
    if (ret < 0 || !m_pFormat) {
        qDebug() << "[MediaRecorder] avformat_alloc_output_context2 错误:" << ret;
        return false;
    }

    if (!(m_pFormat->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&m_pFormat->pb, filePath.toUtf8().constData(),
                         AVIO_FLAG_WRITE);
        if (ret < 0) {
            qDebug() << "[MediaRecorder] avio_open 错误:" << ret;
            return false;
        }
    }

    return true;
}

bool MediaRecorder::openAudio()
{
    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        qDebug() << "[MediaRecorder] AAC 编码器未找到";
        return false;
    }

    m_pAudioStream = avformat_new_stream(m_pFormat, codec);
    if (!m_pAudioStream) return false;
    m_pAudioStream->id = m_pFormat->nb_streams - 1;
    m_pAudioStream->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};

    m_pAudioEncoder = avcodec_alloc_context3(codec);
    if (!m_pAudioEncoder) return false;

    m_pAudioEncoder->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioEncoder->channel_layout = AV_CH_LAYOUT_MONO;
    m_pAudioEncoder->channels = AUDIO_CHANNELS;
    m_pAudioEncoder->bit_rate = AUDIO_BITRATE;
    m_pAudioEncoder->sample_fmt = codec->sample_fmts ? codec->sample_fmts[0] : AV_SAMPLE_FMT_FLTP;
    m_pAudioEncoder->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
    m_pAudioEncoder->profile = FF_PROFILE_AAC_LOW;

    if (m_pFormat->oformat->flags & AVFMT_GLOBALHEADER)
        m_pAudioEncoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    int ret = avcodec_open2(m_pAudioEncoder, codec, nullptr);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] AAC codec open 错误:" << ret;
        return false;
    }

    avcodec_parameters_from_context(m_pAudioStream->codecpar, m_pAudioEncoder);

    m_pResampler = swr_alloc_set_opts(nullptr,
                                   m_pAudioEncoder->channel_layout,
                                   m_pAudioEncoder->sample_fmt,
                                   m_pAudioEncoder->sample_rate,
                                   AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16,
                                   AUDIO_SAMPLE_RATE, 0, nullptr);
    if (!m_pResampler) {
        qDebug() << "[MediaRecorder] swr_alloc_set_opts 失败";
        return false;
    }
    ret = swr_init(m_pResampler);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] swr_init 错误:" << ret;
        return false;
    }

    m_pAudioFrame = av_frame_alloc();
    if (!m_pAudioFrame) return false;
    m_pAudioFrame->format = m_pAudioEncoder->sample_fmt;
    m_pAudioFrame->channel_layout = m_pAudioEncoder->channel_layout;
    m_pAudioFrame->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioFrame->nb_samples = ENCODE_SAMPLES;

    ret = av_frame_get_buffer(m_pAudioFrame, 0);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] 音频帧 get_buffer 错误:" << ret;
        return false;
    }
    TRACE("MEDIA_REC AAC 编码器就绪: %dHz %dch %dkbps fmt=%d",
          AUDIO_SAMPLE_RATE, AUDIO_CHANNELS, AUDIO_BITRATE/1000,
          m_pAudioEncoder->sample_fmt);
    return true;
}

bool MediaRecorder::openVideo()
{
    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        qDebug() << "[MediaRecorder] H.264 编码器未找到";
        return false;
    }

    m_pVideoStream = avformat_new_stream(m_pFormat, codec);
    if (!m_pVideoStream) return false;
    m_pVideoStream->id = m_pFormat->nb_streams - 1;
    m_pVideoStream->time_base = (AVRational){1, m_recFps};
    m_pVideoStream->avg_frame_rate = (AVRational){m_recFps, 1};

    m_pVideoEncoder = avcodec_alloc_context3(codec);
    if (!m_pVideoEncoder) return false;

    m_pVideoEncoder->bit_rate = VIDEO_BITRATE;
    m_pVideoEncoder->width = m_recWidth;
    m_pVideoEncoder->height = m_recHeight;
    m_pVideoEncoder->pix_fmt = AV_PIX_FMT_YUV420P;
    m_pVideoEncoder->time_base = (AVRational){1, m_recFps};
    m_pVideoEncoder->framerate = (AVRational){m_recFps, 1};
    m_pVideoEncoder->gop_size = m_recFps;
    m_pVideoEncoder->max_b_frames = 0;
    m_pVideoEncoder->thread_count = 0;
    m_pVideoEncoder->color_range = AVCOL_RANGE_MPEG;
    m_pVideoEncoder->colorspace = AVCOL_SPC_SMPTE170M;
    m_pVideoEncoder->color_primaries = AVCOL_PRI_BT709;
    m_pVideoEncoder->color_trc = AVCOL_TRC_BT709;

    if (m_pFormat->oformat->flags & AVFMT_GLOBALHEADER)
        m_pVideoEncoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    av_dict_set(&opts, "preset", "fast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
    av_dict_set(&opts, "profile", "main", 0);

    int ret = avcodec_open2(m_pVideoEncoder, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] H.264 codec open 错误:" << ret;
        return false;
    }

    avcodec_parameters_from_context(m_pVideoStream->codecpar, m_pVideoEncoder);

    m_pVideoFrame = av_frame_alloc();
    if (!m_pVideoFrame) return false;
    m_pVideoFrame->format = AV_PIX_FMT_YUV420P;
    m_pVideoFrame->width = m_recWidth;
    m_pVideoFrame->height = m_recHeight;
    m_pVideoFrame->color_range = AVCOL_RANGE_MPEG;
    m_pVideoFrame->colorspace = AVCOL_SPC_SMPTE170M;

    ret = av_frame_get_buffer(m_pVideoFrame, 0);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] 视频帧 get_buffer 错误:" << ret;
        return false;
    }

    m_pScaler = sws_getContext(m_recWidth, m_recHeight, AV_PIX_FMT_BGRA,
                               m_recWidth, m_recHeight, AV_PIX_FMT_YUV420P,
                               SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_pScaler) {
        qDebug() << "[MediaRecorder] sws_getContext 失败";
        return false;
    }

    TRACE("MEDIA_REC H.264 编码器就绪: %dx%d %dkbps fast/main",
          m_recWidth, m_recHeight, VIDEO_BITRATE/1000);
    return true;
}

// ─── 内部：收尾 ───────────────────────────────────────────────

void MediaRecorder::flush()
{
    avcodec_send_frame(m_pAudioEncoder, nullptr);
    writeEncodedPackets(m_pAudioEncoder, m_pAudioStream);
    avcodec_send_frame(m_pVideoEncoder, nullptr);
    writeEncodedPackets(m_pVideoEncoder, m_pVideoStream);
}

void MediaRecorder::writeEncodedPackets(AVCodecContext *enc, AVStream *stream)
{
    while (true) {
        av_packet_unref(m_pPacket);
        int ret = avcodec_receive_packet(enc, m_pPacket);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            TRACE("MEDIA_REC receive_packet 错误: %d", ret);
            break;
        }
        m_pPacket->stream_index = stream->index;
        av_packet_rescale_ts(m_pPacket, enc->time_base, stream->time_base);
        ret = av_interleaved_write_frame(m_pFormat, m_pPacket);
        if (ret < 0 && ++m_writeErrCount <= 5) {
            TRACE("MEDIA_REC interleaved_write 错误: %d", ret);
        }
    }
}

void MediaRecorder::closeMp4()
{
    if (m_pFormat && m_hasHeader) {
        av_write_trailer(m_pFormat);
    }
    if (m_pFormat && m_pFormat->pb) {
        avio_closep(&m_pFormat->pb);
    }
    if (m_pFormat) {
        avformat_free_context(m_pFormat);
        m_pFormat = nullptr;
    }

    if (m_pScaler)      { sws_freeContext(m_pScaler); m_pScaler = nullptr; }
    if (m_pVideoFrame)  { av_frame_free(&m_pVideoFrame); }
    if (m_pVideoEncoder) { avcodec_free_context(&m_pVideoEncoder); }
    // FFmpeg 4.4 原生 AAC 编码器 flush 后进入永久 EOF，不能复用，随会话一起释放
    if (m_pAudioFrame)  { av_frame_free(&m_pAudioFrame); }
    if (m_pResampler)   { swr_free(&m_pResampler); m_pResampler = nullptr; }
    if (m_pAudioEncoder) { avcodec_free_context(&m_pAudioEncoder); }

    m_audioBuffer.clear();
    m_hasHeader = false;
    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}
