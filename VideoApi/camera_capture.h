#pragma once

#include <QObject>
#include <QImage>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <atomic>
#include <vector>
#include <memory>
#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>
#include "video_enc.h"

class FaceDetector;

using namespace std;

// 特效类型
constexpr int EffectNone   = 0;
constexpr int EffectRabbit = 1;
constexpr int EffectHat    = 2;

class CameraCapture : public QObject
{
    Q_OBJECT
public:
    explicit CameraCapture(QObject *parent = nullptr);
    ~CameraCapture();

    static constexpr int IMAGE_WIDTH  = 640;
    static constexpr int IMAGE_HEIGHT = 480;

signals:
    void sig_videoFrame(QByteArray data);
    void sig_localPreviewFrame(QImage img);

public slots:
    void slot_capture();    // 采集定时器(20ms)：抓帧→萌拍→存帧→发射预览
    void slot_encode();     // 编码定时器(40ms)：取最新帧→H.264编码→发射
    void slot_open();       // 打开摄像头
    void slot_close();      // 关闭摄像头
    void slot_requestKeyFrame();
    void setBitrate(int bitrate);
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }
    void slot_setFaceDetect(bool on);
    void slot_setEffect(int type);  // EffectNone=0 EffectRabbit=1 EffectHat=2

private slots:
    void slot_init();  // Worker 线程入口：创建定时器+编码器

private:
    void drawEffect(QImage& frame);  // 人脸检测→叠加贴纸

    QTimer* m_pCaptureTimer = nullptr;
    QTimer* m_pEncodeTimer  = nullptr;
    QImage  m_frame;
    cv::CameraCapture m_camera;
    QThread* m_pWorkerThread = nullptr;
    unique_ptr<VideoEnc> m_pEncoder;

    // 特效 & 人脸检测
    unique_ptr<FaceDetector> m_pFaceDetect;
    bool m_isFaceDetect = false;
    int  m_effectType   = EffectNone;
    QImage m_imgRabbit;
    QImage m_imgHat;
    vector<cv::Rect> m_faces;
    int m_frameCount = 0;

    // 音视频同步
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer*  m_pClock     = nullptr;
};
