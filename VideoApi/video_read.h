#ifndef VIDEO_READ_H
#define VIDEO_READ_H

#include <QObject>
#include <QImage>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <vector>
#include <opencv2/highgui.hpp>
#include "h264_encoder.h"
#include "frame_buffer.h"

using namespace std;

//图片的宽高（提升到 640×480，改善远端画质）
#define IMAGE_WIDTH (640)
#define IMAGE_HEIGHT (480)

//萌拍类型
enum funnyPic_type { fp_none = 0, fp_tuer = 1, fp_hat = 2 };

class Video_Read : public QObject
{
    Q_OBJECT
public:
    explicit Video_Read(QObject *parent = nullptr);
    ~Video_Read();

signals:
    void sig_videoFrame(QByteArray data);  // QByteArray 跨线程安全深拷贝
    void sig_localPreviewFrame(QImage img);  // 本地预览，绕过 H.264 色度丢失

public slots:
    void slot_getVideoFrame();  // 定时采集 → 人脸检测 → 萌拍 → 编码 → 发射信号
    void slot_openVideo();       // 打开摄像头
    void slot_closeVideo();      // 关闭摄像头
    // 网络层丢帧后触发：强制下一帧为 IDR，修复接收端参考链断裂
    void slot_requestCameraKeyFrame();
    // 动态调整码率（RTCP 自适应）
    void setBitrate(int bitrate);
    // 音视频同步：设置采集时间戳写入位置
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

    //人脸检测开关
    void slot_setFaceDetect(bool on);
    //萌拍类型 0=无 1=兔耳朵 2=帽子
    void slot_setFunnyPic(int type);
    void slot_consumeFrame();  // 从 FrameBuffer 取最新帧送入编码器

private slots:
    void slot_startTimerInThread();  // 在 Worker 线程中启动定时器

private:
    QTimer *m_pTimer;
    QThread* m_pWorkerThread;
    cv::VideoCapture m_cap;

    //人脸检测 & 萌拍
    bool m_isFaceDetect;
    int m_funnyPic;
    int m_frameSkip; // 跳帧计数，每5帧检测一次
    QElapsedTimer m_elapsed; // 高精度计时器
    int m_frameCount;      // 已编码帧数
    QImage m_tuer;
    QImage m_hat;
    vector<cv::Rect> m_vecLastFace;
#ifdef USE_H264
    H264Encoder* m_pH264Encoder;
#endif
    FrameBuffer* m_pFrameBuffer;   // 采集→编码之间的帧缓冲队列
    QTimer* m_pConsumeTimer;       // 消费定时器，定时从队列取帧编码
    // 音视频同步：采集时间戳
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;
};

#endif // VIDEO_READ_H
