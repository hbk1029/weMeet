#pragma once

#include <QObject>
#include <QThread>
#include <QList>
#include <QMutex>
#include <QByteArray>
#include <QElapsedTimer>
#include <QMetaType>

extern "C" {
#include "libavcodec/avcodec.h"
}

struct QueuedPacket {
    QByteArray data;
    qint64 captureMs;
};

// 解码器吐出的 YUV420P 裸数据。Y 层完整分辨率，U/V 层各半分辨率
struct YuvFrame {
    QByteArray y, u, v;
};
Q_DECLARE_METATYPE(YuvFrame)

// H.264 解码器 — 独立 Worker 线程
// 主线程投递编码数据 → 环形缓冲队列 → Worker 线程解码 → sig_decodedFrame 传回主线程
class VideoDec : public QObject
{
    Q_OBJECT
public:
    explicit VideoDec(QObject *parent = nullptr);
    ~VideoDec();

public slots:
    void slot_decode(QByteArray data, qint64 captureMs = 0);
    void slot_reset();

signals:
    void sig_decodedFrame(YuvFrame frame, int width, int height, qint64 captureMs = 0);

private slots:
    void slot_process();   // Worker 线程：从队列取包解码

private:
    bool init();
    void destroy();

    QThread* m_pWorkerThread = nullptr;

    // FFmpeg 资源
    AVCodecContext* m_pCodec = nullptr;
    AVFrame*        m_pFrame = nullptr;
    bool m_isReady = false;

    // 环形缓冲队列
    static constexpr int maxQueueSize = 4;
    QList<QueuedPacket> m_packetQueue;
    QMutex m_queueMutex;

    // 可重置计数器
    int m_errSend    = 0;
    int m_errReceive = 0;
    int m_frameCount = 0;
    QElapsedTimer m_frameTimer;
    qint64 m_lastFrameTime = 0;
};
