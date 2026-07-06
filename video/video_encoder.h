#ifndef VIDEO_ENCODER_H
#define VIDEO_ENCODER_H

#include <QObject>
#include <QImage>
#include <QThread>
#include <atomic>

extern "C" {
#include<libavcodec/avcodec.h>
#include<libavutil/imgutils.h>
#include<libswscale/swscale.h>
}

class VideoEncoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoEncoder(QObject *parent = nullptr);
    ~VideoEncoder();
    bool init(int width, int height, int fps, int bitrate);
    void destroy();

private:
    AVCodecContext* m_pEncoder;
    AVFrame*        m_pFrame;
    uint8_t*        m_pBuffer;
    SwsContext*     m_pScaler;
    QThread*        m_pThread;
    int             m_width;
    int             m_height;
    std::atomic<bool> m_keyFrameRequested{false};   // IDR请求标记, slot_encode中检查并消费

signals:
    void sig_encodedData(QByteArray data, qint64 captureMs);

public slots:
    void slot_encode(QImage frame, qint64 captureMs = 0);
    void slot_requestKeyFrame();   // 强制下一帧输出IDR(含SPS/PPS)
    void slot_setBitrate(int bitrate);  // 运行时动态调整码率
};

#endif // VIDEO_ENCODER_H
