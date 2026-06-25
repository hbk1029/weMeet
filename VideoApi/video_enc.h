#pragma once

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

// ---- 视频编码参数 ----
constexpr int FRAME_RATE         = 25;
constexpr int SCREEN_FRAME_RATE  = 25;
constexpr int SCREEN_WIDTH       = 1280;
constexpr int SCREEN_HEIGHT      = 720;
constexpr int CAMERA_BITRATE     = 5000000;  // 摄像头 5Mbps（640×480 @25fps）
constexpr int SCREEN_BITRATE     = 5000000;  // 屏幕共享 5Mbps（1280×720 @25fps）

class VideoEnc : public QObject
{
    Q_OBJECT
public:
    explicit VideoEnc(int width, int height, int bitrate = 400000,
                      const char* profile = "baseline", int fps = 15,
                      const char* tune = "zerolatency",
                      const char* preset = "fast",
                      QObject *parent = nullptr);
    ~VideoEnc();

signals:
    void sig_videoFrame(QByteArray data);
    void sig_frameDone();

public:
    int bitrate() const { return m_pCodec ? m_pCodec->bit_rate : 0; }

public slots:
    void setBitrate(int bitrate);
    void slot_resetStats();
    void slot_encode(QImage img);
    void slot_requestKeyFrame();
    void slot_flush();

private:
    AVCodecContext* m_pCodec  = nullptr;
    AVFrame*        m_pFrame  = nullptr;
    uint8_t*        m_pFrameBuffer = nullptr;
    SwsContext*     m_pScaler = nullptr;
    int m_width  = 0;
    int m_height = 0;
    bool m_requestKeyFrame = false;

    int m_encCount   = 0;
    int m_errSend    = 0;
    int m_errReceive = 0;
};
