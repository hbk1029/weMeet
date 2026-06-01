#include "media_recorder.h"
#include "../tracelog.h"
#include <QDebug>
#include <QDateTime>
#include <cstdio>
#include <cstring>

// ─── 构造/析构 ───────────────────────────────────────────────

MediaRecorder::MediaRecorder(QObject *parent)
    : QObject(parent)
{
    // QThread 不设为 MediaRecorder 的子对象：避免 moveToThread 后父子跨线程
    m_pWorkerThread = new QThread();
    m_pWorkerThread->setObjectName("MediaRecorderThread");
    moveToThread(m_pWorkerThread);
    m_pWorkerThread->start();

    fprintf(stderr, "[MediaRecorder] created, this.thread=%p worker.thread=%p\n",
            (void*)this->thread(), (void*)m_pWorkerThread);

    // m_pkt 预初始化，后续 slot 中复用
    av_init_packet(&m_pkt);
    m_pkt.data = nullptr;
    m_pkt.size = 0;
}

MediaRecorder::~MediaRecorder()
{
    fprintf(stderr, "[MediaRecorder] destructor, isRecording=%d\n",
            (int)m_isRecording.load());

    // 确保录制已停止（使用 BlockingQueuedConnection 等待 Worker 线程完成）
    if (m_isRecording.load()) {
        QMetaObject::invokeMethod(this, "slot_stopRecording",
                                  Qt::BlockingQueuedConnection);
    }

    // 退出并清理 Worker 线程
    m_pWorkerThread->quit();
    if (!m_pWorkerThread->wait(3000)) {
        fprintf(stderr, "[MediaRecorder] Worker thread timeout, terminating\n");
        m_pWorkerThread->terminate();
        m_pWorkerThread->wait(2000);
    }
    delete m_pWorkerThread;
    m_pWorkerThread = nullptr;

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
    // 不阻塞主线程：直接 invokeMethod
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
    fprintf(stderr, "[MediaRecorder] slot_startRecording thread=%p path=%s\n",
            (void*)QThread::currentThread(), filePath.toUtf8().constData());

    if (m_isRecording.load()) {
        fprintf(stderr, "[MediaRecorder] Already recording, ignoring start\n");
        return;
    }

    m_filePath = filePath;
    m_audioBuffer.clear();  // 清空上次录制的残留数据
    m_audioPts = 0;
    m_startTimeMs = QDateTime::currentMSecsSinceEpoch();

    fprintf(stderr, "[MediaRecorder] initMuxer...\n");
    if (!initMuxer(filePath)) {
        fprintf(stderr, "[MediaRecorder] initMuxer FAILED\n");
        closeAll();
        Q_EMIT sig_recordingError("无法创建录制文件: " + filePath);
        return;
    }
    fprintf(stderr, "[MediaRecorder] initMuxer OK, initAudioEncoder...\n");
    if (!initAudioEncoder()) {
        fprintf(stderr, "[MediaRecorder] initAudioEncoder FAILED\n");
        closeAll();
        Q_EMIT sig_recordingError("无法初始化 AAC 音频编码器");
        return;
    }
    fprintf(stderr, "[MediaRecorder] initAudioEncoder OK, initVideoEncoder...\n");
    if (!initVideoEncoder()) {
        fprintf(stderr, "[MediaRecorder] initVideoEncoder FAILED\n");
        closeAll();
        Q_EMIT sig_recordingError("无法初始化 H.264 视频编码器");
        return;
    }
    fprintf(stderr, "[MediaRecorder] initVideoEncoder OK\n");

    // 编码器全部就绪后才写 MP4 文件头（codecpar 参数已填）
    int ret = avformat_write_header(m_pFmtCtx, nullptr);
    if (ret < 0) {
        fprintf(stderr, "[MediaRecorder] avformat_write_header error: %d\n", ret);
        closeAll();
        Q_EMIT sig_recordingError("写入录制文件头失败");
        return;
    }
    fprintf(stderr, "[MediaRecorder] write_header OK\n");

    m_isRecording.store(true);
    fprintf(stderr, "[MediaRecorder] Recording started: %s\n",
            filePath.toUtf8().constData());
    Q_EMIT sig_recordingStarted(filePath);
}

void MediaRecorder::slot_stopRecording()
{
    if (!m_isRecording.load()) return;

    m_isRecording.store(false);
    drainEncoders();
    closeAll();

    fprintf(stderr, "[MediaRecorder] Recording stopped: %s\n",
            m_filePath.toUtf8().constData());
    Q_EMIT sig_recordingStopped(m_filePath);
}

void MediaRecorder::slot_writeAudioFrame(QByteArray pcmData)
{
    static int skipCount = 0;
    if (!m_isRecording.load() || !m_pAudioEncCtx || !m_pAudioFrame) {
        if (++skipCount <= 5)
            TRACE("MEDIA_REC audio skip #%d isRec=%d enc=%p frame=%p",
                  skipCount, (int)m_isRecording.load(), (void*)m_pAudioEncCtx,
                  (void*)m_pAudioFrame);
        return;
    }

    const int expectedSize = AUDIO_FRAME_SAMPLES * 2;  // 960 samples × 2 bytes (S16)
    if (pcmData.size() < expectedSize) {
        static int szErr = 0;
        if (++szErr <= 3)
            TRACE("MEDIA_REC audio frame too small: %d < %d", pcmData.size(), expectedSize);
        return;
    }

    // 追加到累积缓冲，只取前 960 samples（防止意外超量）
    m_audioBuffer.append(pcmData.constData(), expectedSize);

    static int audioFrameCount = 0;
    static int aacPktCount = 0;

    // 每攒够 1024 samples 就编码一帧 AAC
    const int aacFrameBytes = AAC_FRAME_SAMPLES * 2;  // 1024 samples × 2 bytes

    while (m_audioBuffer.size() >= aacFrameBytes) {
        // 取出 1024 samples
        const int16_t *s16Buf = reinterpret_cast<const int16_t*>(m_audioBuffer.constData());

        // S16→FLTP 转换（swr_convert 处理精度/对齐/边界）; 注意要先 make_writable 避免覆盖编码器持有的缓冲
        av_frame_make_writable(m_pAudioFrame);
        m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;
        {
            const uint8_t *srcPlanes[1] = { reinterpret_cast<const uint8_t*>(s16Buf) };
            int converted = swr_convert(m_pSwrCtx,
                                        m_pAudioFrame->data, AAC_FRAME_SAMPLES,
                                        srcPlanes, AAC_FRAME_SAMPLES);
            if (converted < 0) {
                static int swrErr = 0;
                if (++swrErr <= 3)
                    TRACE("MEDIA_REC swr_convert error: %d", converted);
                m_audioBuffer.remove(0, aacFrameBytes);
                continue;
            }
        }

        m_pAudioFrame->pts = m_audioPts;
        m_audioPts += AAC_FRAME_SAMPLES;

        audioFrameCount++;
        if (audioFrameCount <= 5 || audioFrameCount % 50 == 0)
            TRACE("MEDIA_REC audio frame #%d pts=%lld acc_samples=%lld buf=%d",
                  audioFrameCount, m_pAudioFrame->pts, m_audioPts, m_audioBuffer.size());

        int ret = avcodec_send_frame(m_pAudioEncCtx, m_pAudioFrame);
        if (ret < 0) {
            static int audioSendErr = 0;
            if (++audioSendErr <= 3)
                TRACE("MEDIA_REC audio send_frame error: %d", ret);
            // 编码失败也移除已消费数据，避免死循环
            m_audioBuffer.remove(0, aacFrameBytes);
            break;
        }

        // 收取 AAC 编码包并写入 MP4
        while (true) {
            av_packet_unref(&m_pkt);
            ret = avcodec_receive_packet(m_pAudioEncCtx, &m_pkt);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) {
                static int audioRecvErr = 0;
                if (++audioRecvErr <= 3)
                    TRACE("MEDIA_REC audio receive_packet error: %d", ret);
                break;
            }
            aacPktCount++;
            if (aacPktCount <= 5 || aacPktCount % 30 == 0)
                TRACE("MEDIA_REC AAC pkt #%d size=%d pts=%lld (after %d audio frames)",
                      aacPktCount, m_pkt.size, m_pkt.pts, audioFrameCount);

            writeEncodedPacket(&m_pkt, m_pAudioStream);
        }

        // 从缓冲中移除已编码的 1024 samples
        m_audioBuffer.remove(0, aacFrameBytes);
    }
}

void MediaRecorder::slot_writeVideoFrame(QImage image)
{
    if (!m_isRecording.load() || !m_pVideoEncCtx || !m_pVideoFrame || !m_pSwsCtx)
        return;

    if (image.isNull()) return;

    // 统一转为 Format_RGB32（内存布局 BGRA，与 AV_PIX_FMT_BGRA 一致，避免色道错乱）
    QImage src = image.convertToFormat(QImage::Format_RGB32);

    // 缩放到录制分辨率
    QImage scaled = src.scaled(VIDEO_WIDTH, VIDEO_HEIGHT,
                               Qt::IgnoreAspectRatio,
                               Qt::SmoothTransformation);

    // 确保缩放后仍为 RGB32 格式
    if (scaled.format() != QImage::Format_RGB32)
        scaled = scaled.convertToFormat(QImage::Format_RGB32);

    // BGRA → YUV420P
    const uint8_t *srcData[1] = { scaled.constBits() };
    int srcStride[1] = { (int)scaled.bytesPerLine() };

    sws_scale(m_pSwsCtx, srcData, srcStride, 0, VIDEO_HEIGHT,
              m_pVideoFrame->data, m_pVideoFrame->linesize);

    // 视频 PTS：墙钟时间 + 四舍五入（摄像头15fps/屏幕8fps 均正确同步）
    qint64 elapsedMs = QDateTime::currentMSecsSinceEpoch() - m_startTimeMs;
    m_pVideoFrame->pts = (elapsedMs * VIDEO_FPS + 500) / 1000;

    static int vidSendErr = 0;
    static int vidRecvErr = 0;
    static int vidFrameCount = 0;
    vidFrameCount++;
    if (vidFrameCount <= 5 || vidFrameCount % 30 == 0)
        fprintf(stderr, "[MediaRecorder] video frame #%d pts=%lld elapsed=%lldms\n",
                vidFrameCount, m_pVideoFrame->pts, elapsedMs);

    int ret = avcodec_send_frame(m_pVideoEncCtx, m_pVideoFrame);
    if (ret < 0 && ret != AVERROR(EAGAIN)) {
        if (++vidSendErr <= 3)
            fprintf(stderr, "[MediaRecorder] video send_frame error: %d\n", ret);
        return;
    }
    vidSendErr = 0;

    // 收取 H.264 编码包并写入 MP4
    while (true) {
        av_packet_unref(&m_pkt);
        ret = avcodec_receive_packet(m_pVideoEncCtx, &m_pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) {
            if (++vidRecvErr <= 3)
                fprintf(stderr, "[MediaRecorder] video receive_packet error: %d\n", ret);
            break;
        }
        vidRecvErr = 0;
        writeEncodedPacket(&m_pkt, m_pVideoStream);
    }
}

// ─── 内部：MP4 混流初始化 ─────────────────────────────────────

bool MediaRecorder::initMuxer(const QString &filePath)
{
    int ret = avformat_alloc_output_context2(&m_pFmtCtx, nullptr, "mp4",
                                             filePath.toUtf8().constData());
    if (ret < 0 || !m_pFmtCtx) {
        fprintf(stderr, "[MediaRecorder] avformat_alloc_output_context2 error: %d\n", ret);
        return false;
    }

    // 添加音频流（AAC）
    AVCodec *audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (audioCodec) {
        m_pAudioStream = avformat_new_stream(m_pFmtCtx, audioCodec);
        if (m_pAudioStream) {
            m_pAudioStream->id = m_pFmtCtx->nb_streams - 1;
            m_pAudioStream->time_base = (AVRational){1, AUDIO_SAMPLE_RATE};
        }
    }

    // 添加视频流（H.264）
    AVCodec *videoCodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (videoCodec) {
        m_pVideoStream = avformat_new_stream(m_pFmtCtx, videoCodec);
        if (m_pVideoStream) {
            m_pVideoStream->id = m_pFmtCtx->nb_streams - 1;
            m_pVideoStream->time_base = (AVRational){1, VIDEO_FPS};
        }
    }

    // 打开输出文件
    if (!(m_pFmtCtx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&m_pFmtCtx->pb, filePath.toUtf8().constData(),
                         AVIO_FLAG_WRITE);
        if (ret < 0) {
            fprintf(stderr, "[MediaRecorder] avio_open error: %d\n", ret);
            return false;
        }
    }

    // write_header 延迟到编码器初始化后（codecpar 需要先填好 sample_rate 等参数）
    fprintf(stderr, "[MediaRecorder] MP4 muxer created, audio=%d video=%d\n",
            m_pAudioStream ? 1 : 0, m_pVideoStream ? 1 : 0);
    return true;
}

bool MediaRecorder::initAudioEncoder()
{
    if (!m_pAudioStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        fprintf(stderr, "[MediaRecorder] AAC encoder not found\n");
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
    // 注意：不设 strict_std_compliance，避免使用 FFmpeg 4.2.2 的旧版实验 AAC 编码器

    if (m_pFmtCtx->oformat->flags & AVFMT_GLOBALHEADER)
        m_pAudioEncCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *opts = nullptr;
    int ret = avcodec_open2(m_pAudioEncCtx, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        fprintf(stderr, "[MediaRecorder] AAC codec open error: %d\n", ret);
        return false;
    }

    // 复制流参数到 MP4 轨道
    avcodec_parameters_from_context(m_pAudioStream->codecpar, m_pAudioEncCtx);

    // S16→FLTP 重采样器
    m_pSwrCtx = swr_alloc_set_opts(nullptr,
                                   m_pAudioEncCtx->channel_layout,
                                   m_pAudioEncCtx->sample_fmt,
                                   m_pAudioEncCtx->sample_rate,
                                   AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16,
                                   AUDIO_SAMPLE_RATE, 0, nullptr);
    if (!m_pSwrCtx) {
        fprintf(stderr, "[MediaRecorder] swr_alloc_set_opts failed\n");
        return false;
    }
    ret = swr_init(m_pSwrCtx);
    if (ret < 0) {
        fprintf(stderr, "[MediaRecorder] swr_init error: %d\n", ret);
        return false;
    }

    // 创建音频输入帧（复用）
    m_pAudioFrame = av_frame_alloc();
    if (!m_pAudioFrame) return false;
    m_pAudioFrame->format = m_pAudioEncCtx->sample_fmt;
    m_pAudioFrame->channel_layout = m_pAudioEncCtx->channel_layout;
    m_pAudioFrame->sample_rate = AUDIO_SAMPLE_RATE;
    m_pAudioFrame->nb_samples = AAC_FRAME_SAMPLES;

    ret = av_frame_get_buffer(m_pAudioFrame, 0);
    if (ret < 0) {
        fprintf(stderr, "[MediaRecorder] audio frame get_buffer error: %d\n", ret);
        return false;
    }
    fprintf(stderr, "[MediaRecorder] AAC encoder ready: %dHz %dch %dkbps fmt=%d frame_size=%d\n",
            AUDIO_SAMPLE_RATE, AUDIO_CHANNELS, AUDIO_BITRATE / 1000,
            m_pAudioEncCtx->sample_fmt, m_pAudioEncCtx->frame_size);
    return true;
}

bool MediaRecorder::initVideoEncoder()
{
    if (!m_pVideoStream) return false;

    AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        fprintf(stderr, "[MediaRecorder] H.264 encoder not found\n");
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

    // 录制编码参数：fast 平衡画质与 CPU（非实时传输，可适当提升压缩率）
    AVDictionary *opts = nullptr;
    av_dict_set(&opts, "preset", "fast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
    av_dict_set(&opts, "profile", "baseline", 0);

    int ret = avcodec_open2(m_pVideoEncCtx, codec, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        fprintf(stderr, "[MediaRecorder] H.264 codec open error: %d\n", ret);
        return false;
    }

    avcodec_parameters_from_context(m_pVideoStream->codecpar, m_pVideoEncCtx);

    // 创建视频输入帧（复用预分配）
    m_pVideoFrame = av_frame_alloc();
    if (!m_pVideoFrame) return false;
    m_pVideoFrame->format = AV_PIX_FMT_YUV420P;
    m_pVideoFrame->width = VIDEO_WIDTH;
    m_pVideoFrame->height = VIDEO_HEIGHT;

    int frameSize = avpicture_get_size(AV_PIX_FMT_YUV420P,
                                             VIDEO_WIDTH, VIDEO_HEIGHT);
    m_pVideoFrameBuf = (uint8_t*)av_malloc(frameSize);
    if (!m_pVideoFrameBuf) return false;

    avpicture_fill((AVPicture*)m_pVideoFrame, m_pVideoFrameBuf,
                   AV_PIX_FMT_YUV420P, VIDEO_WIDTH, VIDEO_HEIGHT);

    // sws：BGRA→YUV420P（QImage::Format_RGB32 内存布局为 BGRA）
    m_pSwsCtx = sws_getContext(VIDEO_WIDTH, VIDEO_HEIGHT, AV_PIX_FMT_BGRA,
                               VIDEO_WIDTH, VIDEO_HEIGHT, AV_PIX_FMT_YUV420P,
                               SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!m_pSwsCtx) {
        fprintf(stderr, "[MediaRecorder] sws_getContext failed\n");
        return false;
    }

    fprintf(stderr, "[MediaRecorder] H.264 encoder ready: %dx%d %dkbps ultrafast\n",
            VIDEO_WIDTH, VIDEO_HEIGHT, VIDEO_BITRATE / 1000);
    return true;
}

// ─── 内部：收尾 ───────────────────────────────────────────────

void MediaRecorder::drainEncoders()
{
    // 排空音频编码器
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

    // 排空视频编码器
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

    // PTS/DTS 重缩放：编码器时间基 → 流时间基
    pkt->stream_index = stream->index;
    av_packet_rescale_ts(pkt, stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
                              ? m_pAudioEncCtx->time_base
                              : m_pVideoEncCtx->time_base,
                         stream->time_base);

    int ret = av_interleaved_write_frame(m_pFmtCtx, pkt);
    if (ret < 0) {
        static int writeErr = 0;
        if (++writeErr <= 5)
            fprintf(stderr, "[MediaRecorder] interleaved_write error: %d\n", ret);
    }
}

void MediaRecorder::closeAll()
{
    // 写 MP4 文件尾
    if (m_pFmtCtx) {
        av_write_trailer(m_pFmtCtx);
        if (m_pFmtCtx->pb)
            avio_closep(&m_pFmtCtx->pb);
    }

    // 释放视频编码器资源
    if (m_pSwsCtx)      { sws_freeContext(m_pSwsCtx); m_pSwsCtx = nullptr; }
    if (m_pVideoFrameBuf) { av_free(m_pVideoFrameBuf); m_pVideoFrameBuf = nullptr; }
    if (m_pVideoFrame)  { av_frame_free(&m_pVideoFrame); }
    if (m_pVideoEncCtx) { avcodec_free_context(&m_pVideoEncCtx); }

    // 释放音频编码器资源
    if (m_pAudioFrame)  { av_frame_free(&m_pAudioFrame); }
    if (m_pSwrCtx)      { swr_free(&m_pSwrCtx); m_pSwrCtx = nullptr; }
    if (m_pAudioEncCtx) { avcodec_free_context(&m_pAudioEncCtx); }

    // 释放混流器（最后释放，因为 encoder 引用了 stream）
    if (m_pFmtCtx)      { avformat_free_context(m_pFmtCtx); m_pFmtCtx = nullptr; }

    m_audioBuffer.clear();

    m_pAudioStream = nullptr;
    m_pVideoStream = nullptr;
}
