#ifndef SCREEN_SHARE_H
#define SCREEN_SHARE_H

#include <QObject>
#include <QTimer>
#include <QThread>
#include <QImage>
#include "common.h"
#include "h264_encoder.h"
#include "frame_buffer.h"

// 屏幕共享：采集桌面 → H.264 编码 → 发射 sig_videoFrame
// 与 Video_Read 平行独立，复用同一套编码/传输/渲染管线
class ScreenShare : public QObject
{
    Q_OBJECT
public:
    explicit ScreenShare(QObject *parent = nullptr);
    ~ScreenShare();

signals:
    void sig_videoFrame(QByteArray data);  // H.264 编码数据，与 Video_Read 接口一致
    void sig_localPreviewFrame(QImage img); // 本地预览画面，绕过 H.264 编码

public slots:
    void slot_openScreen();   // 开始屏幕采集
    void slot_closeScreen();  // 停止屏幕采集

private slots:
    void slot_captureFrame();  // 定时采集一帧
    void slot_consumeFrame();  // 从 FrameBuffer 取最新帧送入编码器

private:
    QTimer* m_pTimer;           // 采集定时器
    QTimer* m_pConsumeTimer;    // 消费定时器
    QThread* m_pWorkerThread;   // Worker 线程
    H264Encoder* m_pEncoder;    // H.264 编码器
    FrameBuffer* m_pFrameBuffer;// 帧缓冲队列
    int m_frameCount;           // 已采集帧数
};

#endif // SCREEN_SHARE_H
