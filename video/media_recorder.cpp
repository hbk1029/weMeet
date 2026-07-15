#include "media_recorder.h"
#include "../tracelog.h"
#include <QDebug>

// ─── 构造/析构 ───────────────────────────────────────────────

MediaRecorder::MediaRecorder(QObject *parent)
    : QObject(parent)
{
    m_pWorkerThread = std::make_unique<QThread>();
    m_pWorkerThread->setObjectName("MediaRecorderThread");
    moveToThread(m_pWorkerThread.get());
    m_pWorkerThread->start();

    qRegisterMetaType<YuvFrame>("YuvFrame");
    qDebug() << "[MediaRecorder] 已创建, worker 线程已启动";

    m_pPacket.data = nullptr;
    m_pPacket.size = 0;
}

MediaRecorder::~MediaRecorder()
{
    qDebug() << "[MediaRecorder] 析构, isRecording=" << (m_isRecording.load() ? 1 : 0);

    if (m_isRecording.load()) {
        QMetaObject::invokeMethod(this, "slot_stop",
                                  Qt::BlockingQueuedConnection);
    }

    m_pWorkerThread->quit();
    if (!m_pWorkerThread->wait(3000)) {
        qDebug() << "[MediaRecorder] Worker 线程超时, 强制终止";
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(2000);
    }
    m_pWorkerThread.reset();

    closeAll();
    av_packet_unref(&m_pPacket);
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
    QMetaObject::invokeMethod(this, "slot_encodeAudio",
                              Qt::QueuedConnection,
                              Q_ARG(QByteArray, pcmData));
}

void MediaRecorder::pushVideo(const QImage &image)
{
    QMetaObject::invokeMethod(this, "slot_encodeVideo",
                              Qt::QueuedConnection,
                              Q_ARG(QImage, image));
}

void MediaRecorder::pushVideoYuv(YuvFrame frame, int width, int height)
{
    QMetaObject::invokeMethod(this, "slot_encodeVideoYuv",
                              Qt::QueuedConnection,
                              Q_ARG(YuvFrame, frame),
                              Q_ARG(int, width),
                              Q_ARG(int, height));
}

void MediaRecorder::setClock(QElapsedTimer* pClock)
{
    m_pClock = pClock;
}

// ─── Worker 线程槽 ────────────────────────────────────────────

void MediaRecorder::slot_start(const QString &filePath, int width, int height, int fps)
{
    qDebug() << "[MediaRecorder] slot_start path=" << filePath
             << "resolution=" << width << "x" << height << "@" << fps;

    if (m_isRecording.load()) {
        qDebug() << "[MediaRecorder] 已在录制中, 忽略";
        return;
    }

    // 动态分辨率：根据当前视频源设定
    m_recWidth = width;
    m_recHeight = height;
    m_recFps = fps;

    // 重置状态和计数器
    m_filePath = filePath;
    m_audioBuffer.clear();
    m_readPos = 0;
    m_audioPts = 0;
    if (m_pClock)
        m_clockOffsetMs = m_pClock->elapsed();
    else
        m_videoClock.start();
    m_vidSendErrCount = m_vidRecvErrCount = 0;
    m_audioSkipCount = 0;
    m_audioSzErrCount = m_swrErrCount = m_audioSendErrCount = m_audioRecvErrCount = 0;
    m_writeErrCount = 0;

    if (!openMp4(filePath)) {
        qDebug() << "[MediaRecorder] openMp4 失败";
        closeMp4();
        Q_EMIT sig_recordingError("无法创建录制文件: " + filePath);
        return;
    }
    if (!openAudio()) {
        qDebug() << "[MediaRecorder] openAudio 失败";
        closeMp4();
        Q_EMIT sig_recordingError("无法初始化 AAC 音频编码器");
        return;
    }
    if (!openVideo()) {
        qDebug() << "[MediaRecorder] openVideo 失败";
        closeMp4();
        Q_EMIT sig_recordingError("无法初始化 H.264 视频编码器");
        return;
    }

    // 编码器全部就绪后才写 MP4 文件头
    int ret = avformat_write_header(m_pFormat, nullptr);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] avformat_write_header 错误:" << ret;
        closeMp4();
        Q_EMIT sig_recordingError("写入录制文件头失败");
        return;
    }
    m_hasHeader = true;

    m_isRecording.store(true);
    qDebug() << "[MediaRecorder] 录制已开始:" << filePath;
    Q_EMIT sig_recordingStart(filePath);
}

void MediaRecorder::slot_stop()
{
    if (!m_isRecording.load()) return;

    m_isRecording.store(false);
    flush();
    closeMp4();

    qDebug() << "[MediaRecorder] 录制已停止:" << m_filePath;
    Q_EMIT sig_recordingStop(m_filePath);
}

void MediaRecorder::slot_encodeAudio(QByteArray pcmData)
{
    if (!m_isRecording.load() || !m_pAudioEncoder || !m_pAudioFrame) {
        if (++m_audioSkipCount <= 5)
            TRACE("MEDIA_REC 音频跳过 #%d isRec=%d enc=%p frame=%p",
                  m_audioSkipCount, m_isRecording.load() ? 1 : 0,
                  (void*)m_pAudioEncoder, (void*)m_pAudioFrame);
        return;
    }

    const int expectedSize = PCM_FRAME_SAMPLES * BYTES_PER_SAMPLE;
    if (pcmData.size() < expectedSize) {
        if (++m_audioSzErrCount <= 3)
            TRACE("MEDIA_REC 音频帧太小: %d < %d", pcmData.size(), expectedSize);
        return;
    }

    if (m_readPos > 0 && m_audioBuffer.size() == m_readPos) {
        m_audioBuffer.clear();
        m_readPos = 0;
    }

    m_audioBuffer.append(pcmData.constData(), expectedSize);

    const int aacFrameBytes = AAC_FRAME_SAMPLES * BYTES_PER_SAMPLE;

    while (m_audioBuffer.size() - m_readPos >= aacFrameBytes) {
        const int16_t *s16Buf = reinterpret_cast<const int16_t*>(
            m_audioBuffer.constData() + m_readPos);

        if (!encodeAudio(s16Buf)) break;
        m_readPos += aacFrameBytes;
    }
}

bool MediaRecorder::encodeAudio(const int16_t* s16Buf)
{
    av_frame_make_writable(m_pAudioFrame);
    m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;

    const uint8_t *srcPlanes[1] = { reinterpret_cast<const uint8_t*>(s16Buf) };
    int converted = swr_convert(m_pResampler, m_pAudioFrame->data, AAC_FRAME_SAMPLES,
                                srcPlanes, AAC_FRAME_SAMPLES);
    if (converted < 0) {
        if (++m_swrErrCount <= 3)
            TRACE("MEDIA_REC swr_convert 错误: %d", converted);
        return true;  // 跳过该帧继续
    }

    if (m_pClock) {
        // 音频 PTS：time_base={1,48000}，1ms = 48 采样
        m_pAudioFrame->pts = (m_pClock->elapsed() - m_clockOffsetMs) * 48;
    } else {
        m_pAudioFrame->pts = m_audioPts;
        m_audioPts += AAC_FRAME_SAMPLES;
    }

    int ret = avcodec_send_frame(m_pAudioEncoder, m_pAudioFrame);
    if (ret < 0) {
        if (++m_audioSendErrCount <= 3)
            TRACE("MEDIA_REC 音频 send_frame 错误: %d", ret);
        return false;  // 编码器异常，停止
    }

    while (true) {
        av_packet_unref(&m_pPacket);
        ret = avcodec_receive_packet(m_pAudioEncoder, &m_pPacket);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            if (++m_audioRecvErrCount <= 3)
                TRACE("MEDIA_REC 音频 receive_packet 错误: %d", ret);
            break;
        }
        writeFile(&m_pPacket, m_pAudioStream);
    }
    return true;
}

void MediaRecorder::slot_encodeVideo(QImage image)
{
    if (!m_isRecording.load() || !m_pVideoEncoder || !m_pVideoFrame || !m_pScaler)
        return;

    if (image.isNull()) return;

    // BGRA → YUV420P，仅必要时才做格式转换和缩放（QImage 隐式共享，赋值零拷贝）
    QImage src = image;
    if (src.format() != QImage::Format_RGB32)
        src = src.convertToFormat(QImage::Format_RGB32);
    if (src.width() != m_recWidth || src.height() != m_recHeight)
        src = src.scaled(m_recWidth, m_recHeight, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const uint8_t *srcData[1] = { src.constBits() };
    int srcStride[1] = { src.bytesPerLine() };

    sws_scale(m_pScaler, srcData, srcStride, 0, m_recHeight,
              m_pVideoFrame->data, m_pVideoFrame->linesize);

    // 视频 PTS：从会话时钟派生（time_base={1,m_recFps}），四舍五入
    qint64 elapsedMs = m_pClock ? (m_pClock->elapsed() - m_clockOffsetMs) : m_videoClock.elapsed();
    m_pVideoFrame->pts = (elapsedMs * m_recFps + 500) / 1000;

    int ret = avcodec_send_frame(m_pVideoEncoder, m_pVideoFrame);
    if (ret < 0 && ret != AVERROR(EAGAIN)) {
        if (++m_vidSendErrCount <= 3)
            qDebug() << "[MediaRecorder] 视频 send_frame 错误:" << ret;
        return;
    }

    while (true) {
        av_packet_unref(&m_pPacket);
        ret = avcodec_receive_packet(m_pVideoEncoder, &m_pPacket);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            if (++m_vidRecvErrCount <= 3)
                qDebug() << "[MediaRecorder] 视频 receive_packet 错误:" << ret;
            break;
        }
        writeFile(&m_pPacket, m_pVideoStream);
    }
}

void MediaRecorder::slot_encodeVideoYuv(YuvFrame frame, int width, int height)
{
    if (!m_isRecording.load() || !m_pVideoEncoder || !m_pVideoFrame)
        return;

    if (frame.y.isEmpty()) return;

    // 分辨率不匹配时跳过（YUV420P 缩放需单独 sws_ctx，暂不实现）
    if (width != m_recWidth || height != m_recHeight) {
        static int mismatchCount = 0;
        if (++mismatchCount <= 3)
            qDebug() << "[MediaRecorder] YUV 分辨率不匹配:" << width << "x" << height
                     << "期望:" << m_recWidth << "x" << m_recHeight;
        return;
    }

    av_frame_make_writable(m_pVideoFrame);

    // 逐行拷贝 Y 平面（亮度，完整分辨率）
    int halfW = width / 2, halfH = height / 2;
    for (int row = 0; row < height; row++)
        memcpy(m_pVideoFrame->data[0] + row * m_pVideoFrame->linesize[0],
               frame.y.constData() + row * width, width);

    // 逐行拷贝 U 平面（蓝色分量，半分辨率）
    for (int row = 0; row < halfH; row++)
        memcpy(m_pVideoFrame->data[1] + row * m_pVideoFrame->linesize[1],
               frame.u.constData() + row * halfW, halfW);

    // 逐行拷贝 V 平面（红色分量，半分辨率）
    for (int row = 0; row < halfH; row++)
        memcpy(m_pVideoFrame->data[2] + row * m_pVideoFrame->linesize[2],
               frame.v.constData() + row * halfW, halfW);

    // PTS：从会话时钟派生（time_base={1,m_recFps}），四舍五入
    qint64 elapsedMs = m_pClock ? (m_pClock->elapsed() - m_clockOffsetMs) : m_videoClock.elapsed();
    m_pVideoFrame->pts = (elapsedMs * m_recFps + 500) / 1000;

    int ret = avcodec_send_frame(m_pVideoEncoder, m_pVideoFrame);
    if (ret < 0 && ret != AVERROR(EAGAIN)) {
        if (++m_vidSendErrCount <= 3)
            qDebug() << "[MediaRecorder] 视频 send_frame 错误:" << ret;
        return;
    }

    while (true) {
        av_packet_unref(&m_pPacket);
        ret = avcodec_receive_packet(m_pVideoEncoder, &m_pPacket);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            if (++m_vidRecvErrCount <= 3)
                qDebug() << "[MediaRecorder] 视频 receive_packet 错误:" << ret;
            break;
        }
        writeFile(&m_pPacket, m_pVideoStream);
    }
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

    AVCodec *audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (audioCodec) {
        m_pAudioStream = avformat_new_stream(m_pFormat, audioCodec);
        if (m_pAudioStream) {
            m_pAudioStream->id = m_pFormat->nb_streams - 1;
            m_pAudioStream->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
        }
    }

    AVCodec *videoCodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (videoCodec) {
        m_pVideoStream = avformat_new_stream(m_pFormat, videoCodec);
        if (m_pVideoStream) {
            m_pVideoStream->id = m_pFormat->nb_streams - 1;
            m_pVideoStream->time_base = (AVRational){1, m_recFps};
        }
    }

    if (!(m_pFormat->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&m_pFormat->pb, filePath.toUtf8().constData(),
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

bool MediaRecorder::openAudio()
{
    if (m_pAudioEncoder) {  // 已有编码器，直接复用
        avcodec_flush_buffers(m_pAudioEncoder);
        avcodec_parameters_from_context(m_pAudioStream->codecpar, m_pAudioEncoder);
        return true;
    }
    if (!m_pAudioStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        qDebug() << "[MediaRecorder] AAC 编码器未找到";
        return false;
    }

    m_pAudioEncoder = avcodec_alloc_context3(codec);
    if (!m_pAudioEncoder) return false;

    m_pAudioEncoder->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioEncoder->channel_layout = AV_CH_LAYOUT_MONO;
    m_pAudioEncoder->channels = AUDIO_CHANNELS;
    m_pAudioEncoder->bit_rate = AUDIO_BITRATE;
    if (codec->sample_fmts)
        m_pAudioEncoder->sample_fmt = codec->sample_fmts[0];
    else
        m_pAudioEncoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
    m_pAudioEncoder->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
    m_pAudioEncoder->profile = FF_PROFILE_AAC_LOW;

    if (m_pFormat->oformat->flags & AVFMT_GLOBALHEADER)
        m_pAudioEncoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    int ret = avcodec_open2(m_pAudioEncoder, codec, &opts);
    av_dict_free(&opts);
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
    m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;

    ret = av_frame_get_buffer(m_pAudioFrame, 0);
    if (ret < 0) {
        qDebug() << "[MediaRecorder] 音频帧 get_buffer 错误:" << ret;
        return false;
    }
    qDebug() << "[MediaRecorder] AAC 编码器就绪: " << AUDIO_SAMPLE_RATE << "Hz "
             << AUDIO_CHANNELS << "ch " << AUDIO_BITRATE/1000 << "kbps fmt="
             << m_pAudioEncoder->sample_fmt;
    return true;
}

bool MediaRecorder::openVideo()
{
    if (m_pVideoEncoder) {  // 已有编码器，直接复用
        avcodec_flush_buffers(m_pVideoEncoder);
        avcodec_parameters_from_context(m_pVideoStream->codecpar, m_pVideoEncoder);
        return true;
    }
    if (!m_pVideoStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        qDebug() << "[MediaRecorder] H.264 编码器未找到";
        return false;
    }

    m_pVideoEncoder = avcodec_alloc_context3(codec);
    if (!m_pVideoEncoder) return false;

    m_pVideoEncoder->bit_rate = VIDEO_BITRATE;
    m_pVideoEncoder->width = m_recWidth;
    m_pVideoEncoder->height = m_recHeight;
    m_pVideoEncoder->pix_fmt = AV_PIX_FMT_YUV420P;
    m_pVideoEncoder->time_base = (AVRational){1, m_recFps};
    m_pVideoEncoder->gop_size = m_recFps;
    m_pVideoEncoder->max_b_frames = 0;
    m_pVideoEncoder->thread_count = 0;

    if (m_pFormat->oformat->flags & AVFMT_GLOBALHEADER)
        m_pVideoEncoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    av_dict_set(&opts, "preset", "fast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
    av_dict_set(&opts, "profile", "baseline", 0);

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

    int frameSize = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, m_recWidth, m_recHeight, 1);
    m_pVideoBuffer = (uint8_t*)av_malloc(frameSize);
    if (!m_pVideoBuffer) return false;

    av_image_fill_arrays(m_pVideoFrame->data, m_pVideoFrame->linesize,
                         m_pVideoBuffer, AV_PIX_FMT_YUV420P,
                         m_recWidth, m_recHeight, 1);

    m_pScaler = sws_getContext(m_recWidth, m_recHeight, AV_PIX_FMT_BGRA,
                               m_recWidth, m_recHeight, AV_PIX_FMT_YUV420P,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pScaler) {
        qDebug() << "[MediaRecorder] sws_getContext 失败";
        return false;
    }

    qDebug() << "[MediaRecorder] H.264 编码器就绪: " << m_recWidth << "x" << m_recHeight
             << " " << VIDEO_BITRATE/1000 << "kbps fast";
    return true;
}

// ─── 内部：收尾 ───────────────────────────────────────────────

void MediaRecorder::flush()
{
    auto flushOne = [this](AVCodecContext *enc, AVStream *stream) {
        if (!enc) return;
        avcodec_send_frame(enc, nullptr);
        while (true) {
            av_packet_unref(&m_pPacket);
            int ret = avcodec_receive_packet(enc, &m_pPacket);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret >= 0) writeFile(&m_pPacket, stream);
            else break;
        }
    };
    flushOne(m_pAudioEncoder, m_pAudioStream);
    flushOne(m_pVideoEncoder, m_pVideoStream);
}

void MediaRecorder::writeFile(AVPacket *pkt, AVStream *stream)
{
    if (!m_pFormat || !stream) return;

    pkt->stream_index = stream->index;
    av_packet_rescale_ts(pkt, stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
                              ? m_pAudioEncoder->time_base
                              : m_pVideoEncoder->time_base,
                         stream->time_base);

    int ret = av_interleaved_write_frame(m_pFormat, pkt);
    if (ret < 0) {
        if (++m_writeErrCount <= 5)
            qDebug() << "[MediaRecorder] interleaved_write 错误:" << ret;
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

    // 释放视频编码资源，下次录制全新创建（复用 flush 后状态脏导致静默丢帧）
    if (m_pScaler)      { sws_freeContext(m_pScaler); m_pScaler = nullptr; }
    if (m_pVideoBuffer) { av_free(m_pVideoBuffer); m_pVideoBuffer = nullptr; }
    if (m_pVideoFrame)  { av_frame_free(&m_pVideoFrame); }
    if (m_pVideoEncoder) { avcodec_free_context(&m_pVideoEncoder); }

    m_audioBuffer.clear();
    m_readPos = 0;
    m_hasHeader = false;
    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}

void MediaRecorder::closeAll()
{
    // 先确保 muxer 已关闭
    if (m_pFormat) {
        if (m_hasHeader) av_write_trailer(m_pFormat);
        if (m_pFormat->pb) avio_closep(&m_pFormat->pb);
        avformat_free_context(m_pFormat);
        m_pFormat = nullptr;
    }

    if (m_pScaler)      { sws_freeContext(m_pScaler); m_pScaler = nullptr; }
    if (m_pVideoBuffer) { av_free(m_pVideoBuffer); m_pVideoBuffer = nullptr; }
    if (m_pVideoFrame)  { av_frame_free(&m_pVideoFrame); }
    if (m_pVideoEncoder) { avcodec_free_context(&m_pVideoEncoder); }

    if (m_pAudioFrame)  { av_frame_free(&m_pAudioFrame); }
    if (m_pResampler)      { swr_free(&m_pResampler); m_pResampler = nullptr; }
    if (m_pAudioEncoder) { avcodec_free_context(&m_pAudioEncoder); }

    m_audioBuffer.clear();
    m_readPos = 0;
    m_hasHeader = false;
    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}
