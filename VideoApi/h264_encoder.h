#ifndef H264_ENCODER_H
#define H264_ENCODER_H

#define USE_H264

// ---- 视频编码参数 ----
#define FRAME_RATE (15)          // 摄像头帧率
#define SCREEN_FRAME_RATE (8)    // 屏幕共享帧率
#define SCREEN_WIDTH (960)       // 屏幕共享采集宽度
#define SCREEN_HEIGHT (540)      // 屏幕共享采集高度
#define CAMERA_BITRATE  (2000000)   // 摄像头 2Mbps（640×480 @15fps）
#define SCREEN_BITRATE  (2000000)   // 屏幕共享 2Mbps（960×540 @8fps）

#ifdef USE_H264

#include <QObject>
#include <QImage>
#include <QByteArray>

// 抑制 GCC 8.x + FFmpeg + OpenCV 的 SSE 内联函数 constexpr 声明冲突
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
#include "libavutil/opt.h"
#include "libswscale/swscale.h"
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

class H264Encoder : public QObject
{
    Q_OBJECT
public:
    // profile: "baseline"(无CABAC) / "main"(CABAC)
    // fps: 编码器 time_base={1,fps}
    // tune: "zerolatency"(低延迟,摄像头) / "stillimage"(高清晰度,屏幕共享)
    // preset: "fast"(默认) / "superfast"(屏幕共享,降低编码耗时防积压)
    explicit H264Encoder(int width, int height, int bitrate = 400000,
                         const char* profile = "baseline", int fps = 15,
                         const char* tune = "zerolatency",
                         const char* preset = "fast",
                         QObject *parent = nullptr);
    ~H264Encoder();

signals:
    void sig_videoFrame(QByteArray data);
    void sig_frameDone();  // 一帧编码完成（无论成功失败），用于背压/统计

public:
    int  bitrate() const { return m_pCodecCtx ? m_pCodecCtx->bit_rate : 0; }

public slots:
    void setBitrate(int bitrate);  // 运行时动态调整码率（RTCP 自适应，可跨线程调用）
    void resetCounters();          // 重置错误/帧计数器（启停时调用，可跨线程调用）
    void slot_encode(QImage img);  // 接收 RGB888 QImage，sws_scale 直接转 YUV 后送编码器
    void slot_requestKeyFrame();   // 请求下一帧编码为 IDR（切换视频源时调用）
    void slot_flush();             // 排空编码器内部缓冲（停止时调用，发送残留包）

private:
    AVCodecContext* m_pCodecCtx;
    AVFrame* m_pVideoFrame;
    uint8_t* m_pFrameBuffer;
    SwsContext* m_pSwsCtx;
    int m_width;
    int m_height;
    bool m_requestKeyFrame;  // 下一帧强制 IDR

    // 可重置计数器（避免 static 导致启停后状态残留）
    int m_sendErrCount = 0;
    int m_recvErrCount = 0;
    int m_encodedFrameCount = 0;
};

#endif // USE_H264

#endif // H264_ENCODER_H
