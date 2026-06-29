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

using namespace std;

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
    void slot_capture();    // 采集定时器(20ms)：抓帧→存帧→发射预览
    void slot_encode();     // 编码定时器(40ms)：取最新帧→H.264编码→发射
    void slot_open();       // 打开摄像头
    void slot_close();      // 关闭摄像头
    void slot_requestKeyFrame();
    void setBitrate(int bitrate);
    void setCaptureClock(atomic<qint64>* pCaptureMs, QElapsedTimer* pClock) {
        m_pCaptureMs = pCaptureMs; m_pClock = pClock;
    }

private slots:
    void slot_init();  // Worker 线程入口：创建定时器+编码器

private:
    QTimer* m_pCaptureTimer = nullptr;
    QTimer* m_pEncodeTimer  = nullptr;
    QImage  m_frame;
    cv::VideoCapture m_camera;
    QThread* m_pWorkerThread = nullptr;
    unique_ptr<VideoEnc> m_pEncoder;

    // 音视频同步
    atomic<qint64>* m_pCaptureMs = nullptr;
    QElapsedTimer*  m_pClock     = nullptr;
};
