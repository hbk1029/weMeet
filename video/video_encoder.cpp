#include "video_encoder.h"
#include "tracelog.h"
#include<QDebug>

VideoEncoder::VideoEncoder(QObject *parent) : QObject{parent},
    m_pEncoder(nullptr), m_pFrame(nullptr), m_pBuffer(nullptr), m_pScaler(nullptr),
    m_width(0), m_height(0) {

}

VideoEncoder::~VideoEncoder()
{
    destroy();
}

bool VideoEncoder::init(int width, int height, int fps, int bitrate)
{
    // 保存成员变量
    m_width  = width;
    m_height = height;

    // --------------- 编码器 ---------------
    // 查找编码器类型
    AVCodec* encoderType = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!encoderType) {
        qWarning() << "找不到 H264 编码器";
        return false;
    }
    // 创建编码器实例
    m_pEncoder = avcodec_alloc_context3(encoderType);
    if (!m_pEncoder) {
        qWarning() << "创建 H264 编码器失败";
        return false;
    }
    // 配置编码器参数
    // 基础信息
    m_pEncoder->width    = width;
    m_pEncoder->height   = height;
    m_pEncoder->gop_size = fps;
    m_pEncoder->bit_rate = bitrate;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // Bound short H.264 bursts as well as the long-term average. A compact
    // real-time VBV prevents coincident camera/screen IDRs from building
    // hundreds of milliseconds of UDP queue latency.
    m_pEncoder->rc_max_rate = bitrate;
    m_pEncoder->rc_buffer_size = bitrate / 3;
#endif
    m_pEncoder->pix_fmt  = AV_PIX_FMT_YUV420P;            // 像素格式
    m_pEncoder->time_base = {1, fps};                      // 时间基准
    // 低延迟参数
    m_pEncoder->max_b_frames = 0;                          // 关闭 B 帧
    m_pEncoder->thread_count = 1;                          // 单线程低延迟（帧线程会缓冲帧）
    // 打开编码器
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "preset", "superfast", 0);          // 预设: 编码速度
    av_dict_set(&opts, "tune",   "zerolatency", 0);       // 调优: 实时通信
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // High layers need better compression efficiency for hardware camera noise
    // and full-resolution desktop text. Main keeps the low-latency/no-B-frame
    // pipeline while enabling CABAC; low layers retain the compatibility path.
    av_dict_set(&opts, "profile", bitrate >= 5000000 ? "main" : "baseline", 0);
#else
    av_dict_set(&opts, "profile", "baseline", 0);          // 档次: 基础档次
#endif
    av_dict_set(&opts, "x264-params",
                "repeat-headers=1:rc-lookahead=0:sync-lookahead=0:scenecut=0", 0);
    int ret = avcodec_open2(m_pEncoder, encoderType, &opts);
    av_dict_free(&opts);                                   // 释放字典, 防止内存泄漏
    if (ret < 0) {
        qWarning() << "打开 H264 编码器失败";
        return false;
    }

    // --------------- 帧 ---------------
    // 创建空帧
    m_pFrame = av_frame_alloc();
    if (!m_pFrame) {
        qWarning() << "分配 AVFrame 失败";
        return false;
    }
    m_pFrame->width  = m_pEncoder->width;
    m_pFrame->height = m_pEncoder->height;
    m_pFrame->format = m_pEncoder->pix_fmt;                // YUV420P
    // 分配帧缓冲区并挂载到 AVFrame
    int bufSize = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, width, height, 1);
    m_pBuffer = (uint8_t*)av_malloc(bufSize);
    if (!m_pBuffer) {
        qWarning() << "分配帧缓冲区失败";
        return false;
    }
    av_image_fill_arrays(m_pFrame->data, m_pFrame->linesize,
                         m_pBuffer, AV_PIX_FMT_YUV420P, width, height, 1);

    // --------------- RGB→YUV 转换器 ---------------
    m_pScaler = sws_getContext(width, height, AV_PIX_FMT_RGB24,   // 输入: 原始图像
                               width, height, AV_PIX_FMT_YUV420P, // 输出: 转换后图像
                               SWS_FAST_BILINEAR,                // 快速双线性，实时编码无需最高质量
                               nullptr, nullptr, nullptr);        // 高级参数

    // --------------- 完成 ---------------
    return true;
}

void VideoEncoder::destroy()
{
    // 释放转换器
    if (m_pScaler) {
        sws_freeContext(m_pScaler);
        m_pScaler = nullptr;
    }
    // 释放缓冲区
    if (m_pBuffer) {
        av_free(m_pBuffer);
        m_pBuffer = nullptr;
    }
    // 释放帧
    if (m_pFrame) {
        av_frame_free(&m_pFrame);
    }
    // 释放编码器
    if (m_pEncoder) {
        avcodec_send_frame(m_pEncoder, nullptr);             // 冲刷编码器缓冲
        avcodec_free_context(&m_pEncoder);
    }
}

void VideoEncoder::slot_requestKeyFrame()
{
    // 冲刷编码器内部缓冲（丢掉尚在缓冲中的旧帧），确保下一帧是干净的 IDR
    if (m_pEncoder) {
        avcodec_flush_buffers(m_pEncoder);
    }
    m_keyFrameRequested = true;
    TRACE("VIDEOENC IDR requested + encoder flushed");
}

void VideoEncoder::slot_setBitrate(int bitrate)
{
    if (!m_pEncoder) return;
    m_pEncoder->bit_rate = bitrate;
    m_pEncoder->rc_max_rate = bitrate;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    m_pEncoder->rc_buffer_size = bitrate / 3;
#else
    m_pEncoder->rc_buffer_size = bitrate * 2;
#endif
    qDebug() << "VideoEncoder: bitrate adjusted to" << bitrate / 1000 << "kbps";
}

void VideoEncoder::slot_encode(QImage frame, qint64 captureMs)
{
    // 判空
    if (!m_pEncoder || !m_pFrame || !m_pScaler) {
        TRACE("VIDEOENC null ptr: enc=%d frame=%d scaler=%d", !!m_pEncoder, !!m_pFrame, !!m_pScaler);
        return;
    }
    // 尺寸与格式校验
    if (frame.width() != m_width || frame.height() != m_height) {
        TRACE("VIDEOENC size mismatch: frame=%dx%d expected=%dx%d",
              frame.width(), frame.height(), m_width, m_height);
        return;
    }
    if (frame.format() != QImage::Format_RGB888) {
        frame = frame.convertToFormat(QImage::Format_RGB888);
    }

    // RGB → YUV 格式转换
    const uint8_t* srcData[1]   = { frame.constBits() };     // 像素首地址
    int            srcStride[1] = { frame.bytesPerLine() };  // 行间距
    sws_scale(m_pScaler, srcData, srcStride,
              0, m_height,                                   // 从第 0 行开始, 处理 m_height 行
              m_pFrame->data, m_pFrame->linesize);           // 目标数据首地址和行间距

    // 强制IDR: slot_requestKeyFrame()设置标记, 此处消费
    if (m_keyFrameRequested.exchange(false)) {
        m_pFrame->pict_type = AV_PICTURE_TYPE_I;
        m_pFrame->key_frame = 1;
        // 只设标志位，不调flush（避免清除标志或引入EOF/花屏）
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    } else {
        // AVFrame 会在编码间复用；强制 IDR 后必须恢复自动图片类型，
        // 否则后续每一帧都会继承 I 帧标志，导致码率利用率和清晰度显著下降。
        m_pFrame->pict_type = AV_PICTURE_TYPE_NONE;
        m_pFrame->key_frame = 0;
#endif
    }

    // 送入编码器
    for (int i = 0; i < 3; i++) {                            // 最多重试 3 次
        int ret = avcodec_send_frame(m_pEncoder, m_pFrame);
        if (ret == 0) {
            break;                                           // 成功送入
        } else if (ret == AVERROR(EAGAIN)) {
            // 输出队列空间不足, 先取出已编码数据
            AVPacket drainPkt = {};
            while (true) {
                ret = avcodec_receive_packet(m_pEncoder, &drainPkt);
                if (ret == 0) {
                    Q_EMIT sig_encodedData(QByteArray((const char*)drainPkt.data, drainPkt.size), captureMs);
                    av_packet_unref(&drainPkt);
                } else if (ret == AVERROR(EAGAIN)) {
                    break;
                } else {
                    // 其他错误, 放弃本次编码
                    TRACE("VIDEOENC drain error ret=%d", ret);
                    av_packet_unref(&drainPkt);
                    return;
                }
            }
        } else {
            TRACE("VIDEOENC send error ret=%d i=%d", ret, i);
            return;                                          // 其他错误, 放弃本次编码
        }
    }

    // 取出编码后的数据包
    AVPacket pkt = {};
    while (true) {
        int ret = avcodec_receive_packet(m_pEncoder, &pkt);
        if (ret == 0) {
            Q_EMIT sig_encodedData(QByteArray((const char*)pkt.data, pkt.size), captureMs);
            av_packet_unref(&pkt);
        } else if (ret == AVERROR(EAGAIN)) {
            break;                                           // 输出队列已空
        } else {
            TRACE("VIDEOENC recv error ret=%d", ret);
            av_packet_unref(&pkt);
            return;                                          // 其他错误
        }
    }
    static int okCount = 0;
    if (++okCount % 30 == 0)
        TRACE("VIDEOENC ok #%d", okCount);
}
