#include "media_recorder.h"
#include "../tracelog.h"
#include <QDebug>

// ─── 构造/析构 ───────────────────────────────────────────────

MediaRecorder::MediaRecorder(QObject *parent)
    : QObject(parent)
{
    m_pWorkerThread = new QThread();
    m_pWorkerThread->setObjectName("MediaRecorderThread");
    moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();

    qDebug() << "[MediaRecorder] 已创建, worker 线程已启动";

    av_init_packet(&m_pkt);
    m_pkt.data = nullptr;
    m_pkt.size = 0;
}

MediaRecorder::~MediaRecorder()
{
    qDebug() << "[MediaRecorder] 析构, isRecording=" << (int)m_isRecording.load();

    if (m_isRecording.load()) {
        QMetaObject::invokeMethod(this, "slot_stopRecording",
                                  Qt::BlockingQueuedConnection);
    }

    m_pWorkerThread->quit();
    if (!m_pWorkerThread->wait(3000)) {
        qDebug() << "[MediaRecorder] Worker 线程超时, 强制终止";
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(2000);
    }
    delete m_pWorkerThread;
    m_pWorkerThread = nullptr;

    destroyAll();
    av_packet_unref(&m_pkt);
}

// ─── 公开接口（主线程调用，QueuedConnection 转发）─────────────────

void MediaRecorder::startRecording(const QString &filePath)
{
    QMetaObject::invokeMethod(this, "slot_startRecording",
                              Qt::QueuedConnection,
                              Q_ARG(QString, filePath));
}

void MediaRecorder::stopRecording()
{
    QMetaObject::invokeMethod(this, "slot_stopRecording",
                              Qt::QueuedConnection);
}

void MediaRecorder::writeAudioFrame(const QByteArray &pcmData)
{
    QMetaObject::invokeMethod(this, "slot_writeAudioFrame",
                              Qt::QueuedConnection,
                              Q_ARG(QByteArray, pcmData));
}

void MediaRecorder::writeVideoFrame(const QImage &image)
{
    QMetaObject::invokeMethod(this, "slot_writeVideoFrame",
                              Qt::QueuedConnection,
                              Q_ARG(QImage, image));
}

// ─── Worker 线程槽 ────────────────────────────────────────────

void MediaRecorder::slot_startRecording(const QString &filePath)
{
    qDebug() << "[MediaRecorder] slot_startRecording path=" << filePath;

    if (m_isRecording.load()) {
        qDebug() << "[MediaRecorder] 已在录制中, 忽略";
        return;
    }

    // 重置状态和计数器
    m_filePath = filePath;
    m_audioBuffer.clear();
    m_audioBufOffset = 0;
    m_audioPts = 0;
    m_elapsedTimer.start();
    m_vidFrameCount = m_vidSendErrCount = m_vidRecvErrCount = 0;
    m_audioFrameCount = m_aacPktCount = m_audioSkipCount = 0;
    m_audioSzErrCount = m_swrErrCount = m_audioSendErrCount = m_audioRecvErrCount = 0;
    m_writeErrCount = 0;

    if (!initMuxer(filePath)) {
        qDebug() << "[MediaRecorder] initMuxer 失败";
        closeMuxer();
        Q_EMIT sig_recordingError("无法创建录制文件: " + filePath);
        return;
    }
    if (!ensureAudioEncoder()) {
        qDebug() << "[MediaRecorder] ensureAudioEncoder 失败";
        closeMuxer();
        Q_EMIT sig_recordingError("无法初始化 AAC 音频编码器");
        return;
    }
    if (!ensureVideoEncoder()) {
        qDebug() << "[MediaRecorder] ensureVideoEncoder 失败";
        closeMuxer();
        Q_EMIT sig_recordingError("无法初始化 H.264 视频编码器");
        return;
    }

    // 编码器全部就绪后才写 MP4 文件头
    int ret = avformat_write_header(m_pFmtCtx, nullptr);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] avformat_write_header 错误:" << ret;
        closeMuxer();
        Q_EMIT sig_recordingError("写入录制文件头失败");
        return;
    }
    m_headerWritten = true;

    m_isRecording.store(true);
    qDebug() << "[MediaRecorder] 录制已开始:" << filePath;
    Q_EMIT sig_recordingStarted(filePath);
}

void MediaRecorder::slot_stopRecording()
{
    if (!m_isRecording.load()) return;

    m_isRecording.store(false);
    flushEncoders();
    closeMuxer();

    qDebug() << "[MediaRecorder] 录制已停止:" << m_filePath;
    Q_EMIT sig_recordingStopped(m_filePath);
}

void MediaRecorder::slot_writeAudioFrame(QByteArray pcmData)
{
    if (!m_isRecording.load() || !m_pAudioEncCtx || !m_pAudioFrame) {
        if (++m_audioSkipCount <= 5)
            TRACE("MEDIA_REC 音频跳过 #%d isRec=%d enc=%p frame=%p",
                  m_audioSkipCount, (int)m_isRecording.load(),
                  (void*)m_pAudioEncCtx, (void*)m_pAudioFrame);
        return;
    }

    const int expectedSize = AUDIO_FRAME_SAMPLES * 2;
    if (pcmData.size() < expectedSize) {
        if (++m_audioSzErrCount <= 3)
            TRACE("MEDIA_REC 音频帧太小: %d < %d", pcmData.size(), expectedSize);
        return;
    }

    // 紧凑：如果游标已推进过半且无剩余数据，复位到缓冲区开头
    if (m_audioBufOffset > 0 && m_audioBuffer.size() == m_audioBufOffset) {
        m_audioBuffer.clear();
        m_audioBufOffset = 0;
    }

    m_audioBuffer.append(pcmData.constData(), expectedSize);

    const int aacFrameBytes = AAC_FRAME_SAMPLES * 2;

    while (m_audioBuffer.size() - m_audioBufOffset >= aacFrameBytes) {
        const int16_t *s16Buf = reinterpret_cast<const int16_t*>(
            m_audioBuffer.constData() + m_audioBufOffset);

        av_frame_make_writable(m_pAudioFrame);
        m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;
        {
            const uint8_t *srcPlanes[1] = { reinterpret_cast<const uint8_t*>(s16Buf) };
            int converted = swr_convert(m_pSwrCtx,
                                        m_pAudioFrame->data, AAC_FRAME_SAMPLES,
                                        srcPlanes, AAC_FRAME_SAMPLES);
            if (converted < 0) {
                if (++m_swrErrCount <= 3)
                    TRACE("MEDIA_REC swr_convert 错误: %d", converted);
                m_audioBufOffset += aacFrameBytes;
                continue;
            }
        }

        m_pAudioFrame->pts = m_audioPts;
        m_audioPts += AAC_FRAME_SAMPLES;

        m_audioFrameCount++;
        if (m_audioFrameCount <= 5 || m_audioFrameCount % 50 == 0)
            TRACE("MEDIA_REC 音频帧 #%d pts=%lld acc=%lld buf=%d off=%d",
                  m_audioFrameCount, m_pAudioFrame->pts, m_audioPts,
                  (int)m_audioBuffer.size(), m_audioBufOffset);

        int ret = avcodec_send_frame(m_pAudioEncCtx, m_pAudioFrame);
        if (ret < 0) {
            if (++m_audioSendErrCount <= 3)
                TRACE("MEDIA_REC 音频 send_frame 错误: %d", ret);
            m_audioBufOffset += aacFrameBytes;
            break;
        }

        while (true) {
            av_packet_unref(&m_pkt);
            ret = avcodec_receive_packet(m_pAudioEncCtx, &m_pkt);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) {
                if (++m_audioRecvErrCount <= 3)
                    TRACE("MEDIA_REC 音频 receive_packet 错误: %d", ret);
                break;
            }
            m_aacPktCount++;
            if (m_aacPktCount <= 5 || m_aacPktCount % 30 == 0)
                TRACE("MEDIA_REC AAC 包 #%d size=%d pts=%lld",
                      m_aacPktCount, m_pkt.size, m_pkt.pts);

            writeEncodedPacket(&m_pkt, m_pAudioStream);
        }

        m_audioBufOffset += aacFrameBytes;
    }
}

void MediaRecorder::slot_writeVideoFrame(QImage image)
{
    if (!m_isRecording.load() || !m_pVideoEncCtx || !m_pVideoFrame || !m_pSwsCtx)
        return;

    if (image.isNull()) return;

    // BGRA → YUV420P，仅必要时才做格式转换和缩放（QImage 隐式共享，赋值零拷贝）
    QImage src = image;
    if (src.format() != QImage::Format_RGB32)
        src = src.convertToFormat(QImage::Format_RGB32);
    if (src.width() != VIDEO_WIDTH || src.height() != VIDEO_HEIGHT)
        src = src.scaled(VIDEO_WIDTH, VIDEO_HEIGHT, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const uint8_t *srcData[1] = { src.constBits() };
    int srcStride[1] = { (int)src.bytesPerLine() };

    sws_scale(m_pSwsCtx, srcData, srcStride, 0, VIDEO_HEIGHT,
              m_pVideoFrame->data, m_pVideoFrame->linesize);

    // 视频 PTS：用 QElapsedTimer 单调时钟，四舍五入
    qint64 elapsedMs = m_elapsedTimer.elapsed();
    m_pVideoFrame->pts = (elapsedMs * VIDEO_FPS + 500) / 1000;

    m_vidFrameCount++;
    if (m_vidFrameCount <= 5 || m_vidFrameCount % 30 == 0)
        TRACE("MEDIA_REC 视频帧 #%d pts=%lld elapsed=%lldms",
              m_vidFrameCount, m_pVideoFrame->pts, elapsedMs);

    int ret = avcodec_send_frame(m_pVideoEncCtx, m_pVideoFrame);
    if (ret < 0 && ret != AVERROR(EAGAIN)) {
        if (++m_vidSendErrCount <= 3)
            qDebug() << "[MediaRecorder] 视频 send_frame 错误:" << ret;
        return;
    }
    m_vidSendErrCount = 0;

    while (true) {
        av_packet_unref(&m_pkt);
        ret = avcodec_receive_packet(m_pVideoEncCtx, &m_pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            if (++m_vidRecvErrCount <= 3)
                qDebug() << "[MediaRecorder] 视频 receive_packet 错误:" << ret;
            break;
        }
        m_vidRecvErrCount = 0;
        writeEncodedPacket(&m_pkt, m_pVideoStream);
    }
}

// ─── 内部：MP4 混流初始化 ─────────────────────────────────────

bool MediaRecorder::initMuxer(const QString &filePath)
{
    int ret = avformat_alloc_output_context2(&m_pFmtCtx, nullptr, "mp4",
                                             filePath.toUtf8().constData());
    if (ret < 0 || !m_pFmtCtx) {
        qDebug() << "[MediaRecorder] avformat_alloc_output_context2 错误:" << ret;
        return false;
    }

    AVCodec *audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (audioCodec) {
        m_pAudioStream = avformat_new_stream(m_pFmtCtx, audioCodec);
        if (m_pAudioStream) {
            m_pAudioStream->id = m_pFmtCtx->nb_streams - 1;
            m_pAudioStream->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
        }
    }

    AVCodec *videoCodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (videoCodec) {
        m_pVideoStream = avformat_new_stream(m_pFmtCtx, videoCodec);
        if (m_pVideoStream) {
            m_pVideoStream->id = m_pFmtCtx->nb_streams - 1;
            m_pVideoStream->time_base = (AVRational){1, VIDEO_FPS};
        }
    }

    if (!(m_pFmtCtx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&m_pFmtCtx->pb, filePath.toUtf8().constData(),
                         AVIO_FLAG_WRITE);
        if (ret < 0) {
            qDebug() << "[MediaRecorder] avio_open 错误:" << ret;
            return false;
        }
    }

    qDebug() << "[MediaRecorder] MP4 混流器已创建, 音频=" << (m_pAudioStream ? 1 : 0)
             << " 视频=" << (m_pVideoStream ? 1 : 0);
    return true;
}

bool MediaRecorder::ensureAudioEncoder()
{
    if (m_pAudioEncCtx) {  // 已有编码器，直接复用
        avcodec_flush_buffers(m_pAudioEncCtx);
        avcodec_parameters_from_context(m_pAudioStream->codecpar, m_pAudioEncCtx);
        return true;
    }
    if (!m_pAudioStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        qDebug() << "[MediaRecorder] AAC 编码器未找到";
        return false;
    }

    m_pAudioEncCtx = avcodec_alloc_context3(codec);
    if (!m_pAudioEncCtx) return false;

    m_pAudioEncCtx->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioEncCtx->channel_layout = AV_CH_LAYOUT_MONO;
    m_pAudioEncCtx->channels = AUDIO_CHANNELS;
    m_pAudioEncCtx->bit_rate = AUDIO_BITRATE;
    if (codec->sample_fmts)
        m_pAudioEncCtx->sample_fmt = codec->sample_fmts[0];
    else
        m_pAudioEncCtx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    m_pAudioEncCtx->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
    m_pAudioEncCtx->profile = FF_PROFILE_AAC_LOW;

    if (m_pFmtCtx->oformat->flags & AVFMT_GLOBALHEADER)
        m_pAudioEncCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    int ret = avcodec_open2(m_pAudioEncCtx, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] AAC codec open 错误:" << ret;
        return false;
    }

    avcodec_parameters_from_context(m_pAudioStream->codecpar, m_pAudioEncCtx);

    m_pSwrCtx = swr_alloc_set_opts(nullptr,
                                   m_pAudioEncCtx->channel_layout,
                                   m_pAudioEncCtx->sample_fmt,
                                   m_pAudioEncCtx->sample_rate,
                                   AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16,
                                   AUDIO_SAMPLE_RATE, 0, nullptr);
    if (!m_pSwrCtx) {
        qDebug() << "[MediaRecorder] swr_alloc_set_opts 失败";
        return false;
    }
    ret = swr_init(m_pSwrCtx);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] swr_init 错误:" << ret;
        return false;
    }

    m_pAudioFrame = av_frame_alloc();
    if (!m_pAudioFrame) return false;
    m_pAudioFrame->format = m_pAudioEncCtx->sample_fmt;
    m_pAudioFrame->channel_layout = m_pAudioEncCtx->channel_layout;
    m_pAudioFrame->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;

    ret = av_frame_get_buffer(m_pAudioFrame, 0);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] 音频帧 get_buffer 错误:" << ret;
        return false;
    }
    qDebug() << "[MediaRecorder] AAC 编码器就绪: " << AUDIO_SAMPLE_RATE << "Hz "
             << AUDIO_CHANNELS << "ch " << AUDIO_BITRATE/1000 << "kbps fmt="
             << m_pAudioEncCtx->sample_fmt;
    return true;
}

bool MediaRecorder::ensureVideoEncoder()
{
    if (m_pVideoEncCtx) {  // 已有编码器，直接复用
        avcodec_flush_buffers(m_pVideoEncCtx);
        avcodec_parameters_from_context(m_pVideoStream->codecpar, m_pVideoEncCtx);
        return true;
    }
    if (!m_pVideoStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        qDebug() << "[MediaRecorder] H.264 编码器未找到";
        return false;
    }

    m_pVideoEncCtx = avcodec_alloc_context3(codec);
    if (!m_pVideoEncCtx) return false;

    m_pVideoEncCtx->bit_rate = VIDEO_BITRATE;
    m_pVideoEncCtx->width = VIDEO_WIDTH;
    m_pVideoEncCtx->height = VIDEO_HEIGHT;
    m_pVideoEncCtx->pix_fmt = AV_PIX_FMT_YUV420P;
    m_pVideoEncCtx->time_base = (AVRational){1, VIDEO_FPS};
    m_pVideoEncCtx->gop_size = 12;
    m_pVideoEncCtx->max_b_frames = 0;
    m_pVideoEncCtx->thread_count = 0;

    if (m_pFmtCtx->oformat->flags & AVFMT_GLOBALHEADER)
        m_pVideoEncCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    av_dict_set(&opts, "preset", "fast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
    av_dict_set(&opts, "profile", "baseline", 0);

    int ret = avcodec_open2(m_pVideoEncCtx, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] H.264 codec open 错误:" << ret;
        return false;
    }

    avcodec_parameters_from_context(m_pVideoStream->codecpar, m_pVideoEncCtx);

    m_pVideoFrame = av_frame_alloc();
    if (!m_pVideoFrame) return false;
    m_pVideoFrame->format = AV_PIX_FMT_YUV420P;
    m_pVideoFrame->width = VIDEO_WIDTH;
    m_pVideoFrame->height = VIDEO_HEIGHT;

    int frameSize = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, VIDEO_WIDTH, VIDEO_HEIGHT, 1);
    m_pVideoFrameBuf = (uint8_t*)av_malloc(frameSize);
    if (!m_pVideoFrameBuf) return false;

    av_image_fill_arrays(m_pVideoFrame->data, m_pVideoFrame->linesize,
                         m_pVideoFrameBuf, AV_PIX_FMT_YUV420P,
                         VIDEO_WIDTH, VIDEO_HEIGHT, 1);

    m_pSwsCtx = sws_getContext(VIDEO_WIDTH, VIDEO_HEIGHT, AV_PIX_FMT_BGRA,
                               VIDEO_WIDTH, VIDEO_HEIGHT, AV_PIX_FMT_YUV420P,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        qDebug() << "[MediaRecorder] sws_getContext 失败";
        return false;
    }

    qDebug() << "[MediaRecorder] H.264 编码器就绪: " << VIDEO_WIDTH << "x" << VIDEO_HEIGHT
             << " " << VIDEO_BITRATE/1000 << "kbps fast";
    return true;
}

// ─── 内部：收尾 ───────────────────────────────────────────────

void MediaRecorder::flushEncoders()
{
    if (m_pAudioEncCtx) {
        avcodec_send_frame(m_pAudioEncCtx, nullptr);
        while (true) {
            av_packet_unref(&m_pkt);
            int ret = avcodec_receive_packet(m_pAudioEncCtx, &m_pkt);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret >= 0) writeEncodedPacket(&m_pkt, m_pAudioStream);
            else break;
        }
    }

    if (m_pVideoEncCtx) {
        avcodec_send_frame(m_pVideoEncCtx, nullptr);
        while (true) {
            av_packet_unref(&m_pkt);
            int ret = avcodec_receive_packet(m_pVideoEncCtx, &m_pkt);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret >= 0) writeEncodedPacket(&m_pkt, m_pVideoStream);
            else break;
        }
    }
}

void MediaRecorder::writeEncodedPacket(AVPacket *pkt, AVStream *stream)
{
    if (!m_pFmtCtx || !stream) return;

    pkt->stream_index = stream->index;
    av_packet_rescale_ts(pkt, stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
                              ? m_pAudioEncCtx->time_base
                              : m_pVideoEncCtx->time_base,
                         stream->time_base);

    int ret = av_interleaved_write_frame(m_pFmtCtx, pkt);
    if (ret < 0) {
        if (++m_writeErrCount <= 5)
            qDebug() << "[MediaRecorder] interleaved_write 错误:" << ret;
    }
}

void MediaRecorder::closeMuxer()
{
    if (m_pFmtCtx && m_headerWritten) {
        av_write_trailer(m_pFmtCtx);
    }
    if (m_pFmtCtx && m_pFmtCtx->pb) {
        avio_closep(&m_pFmtCtx->pb);
    }
    if (m_pFmtCtx) {
        avformat_free_context(m_pFmtCtx);
        m_pFmtCtx = nullptr;
    }

    m_audioBuffer.clear();
    m_audioBufOffset = 0;
    m_headerWritten = false;
    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}

void MediaRecorder::destroyAll()
{
    // 先确保 muxer 已关闭
    if (m_pFmtCtx) {
        if (m_headerWritten) av_write_trailer(m_pFmtCtx);
        if (m_pFmtCtx->pb) avio_closep(&m_pFmtCtx->pb);
        avformat_free_context(m_pFmtCtx);
        m_pFmtCtx = nullptr;
    }

    if (m_pSwsCtx)      { sws_freeContext(m_pSwsCtx); m_pSwsCtx = nullptr; }
    if (m_pVideoFrameBuf) { av_free(m_pVideoFrameBuf); m_pVideoFrameBuf = nullptr; }
    if (m_pVideoFrame)  { av_frame_free(&m_pVideoFrame); }
    if (m_pVideoEncCtx) { avcodec_free_context(&m_pVideoEncCtx); }

    if (m_pAudioFrame)  { av_frame_free(&m_pAudioFrame); }
    if (m_pSwrCtx)      { swr_free(&m_pSwrCtx); m_pSwrCtx = nullptr; }
    if (m_pAudioEncCtx) { avcodec_free_context(&m_pAudioEncCtx); }

    m_audioBuffer.clear();
    m_audioBufOffset = 0;
    m_headerWritten = false;
    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}
