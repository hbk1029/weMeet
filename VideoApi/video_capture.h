#ifndef VIDEO_CAPTURE_H
#define VIDEO_CAPTURE_H

#include <QObject>
#include <QImage>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <vector>
#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>
#include "video_enc.h"

using namespace std;

//图片的宽高
#define IMAGE_WIDTH (640)
#define IMAGE_HEIGHT (480)

//萌拍类型
enum funnyPic_type { fp_none = 0, fp_tuer = 1, fp_hat = 2 };

class VideoCapture : public QObject
{
    Q_OBJECT
public:
    explicit VideoCapture(QObject *parent = nullptr);
    ~VideoCapture();

signals:
    void sig_videoFrame(QByteArray data);  // QByteArray 跨线程安全深拷贝
    void sig_localPreviewFrame(QImage img);  // 本地预览，绕过 H.264 色度丢失

public slots:
    void slot_getVideoFrame();  // 定时采集 → 人脸检测 → 萌拍 → 编码 → 发射信号
    void slot_openCamera();       // 打开摄像头
    void slot_closeCamera();      // 关闭摄像头
    // 网络层丢帧后触发：强制下一帧为 IDR，修复接收端参考链断裂
    void slot_requestKeyFrame();
    // 动态调整码率（RTCP 自适应）
    void setBitrate(int bitrate);
    // 音视频同步：设置采集时间戳写入位置
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

    //人脸检测开关
    void slot_faceDetect(bool on);
    //萌拍类型 0=无 1=兔耳朵 2=帽子
    void slot_setFunnyPic(int type);

private slots:
    void slot_startTimerInThread();  // 在 Worker 线程中启动定时器

private:
    QTimer *m_pCaptureTimer;
    cv::VideoCapture m_cap;

    //人脸检测 & 萌拍
    bool m_isFaceDetect;
    int m_funnyPic;
    int m_frameCount;      // 已编码帧数（兼用于萌拍跳帧：每5帧检测一次）
    QThread* m_pWorkerThread;
    QImage m_tuer;
    QImage m_hat;
    vector<cv::Rect> m_vecLastFace;
#ifdef USE_H264
    VideoEnc* m_pVideoEncoder;
#endif
    // 音视频同步：采集时间戳
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer* m_pClock = nullptr;

    // 帧率控制
    QElapsedTimer m_encodeTimer;
    static constexpr int kFrameIntervalMs = 1000 / FRAME_RATE;  // 25fps → 40ms
};

#endif // VIDEO_CAPTURE_H
