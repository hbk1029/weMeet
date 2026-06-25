#pragma once

#include <QObject>
#include <QThread>
#include <QImage>
#include <QList>
#include <QMutex>
#include <QByteArray>
#include <QElapsedTimer>

// 抑制 GCC 8.x + FFmpeg + OpenCV 的 SSE 内联函数 constexpr 声明冲突
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
extern "C" {
#include "libavcodec/avcodec.h"
#include "libswscale/swscale.h"
#include "libavutil/imgutils.h"
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

struct QueuedPacket {
    QByteArray data;
    qint64 captureMs;
};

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
    void sig_decodedFrame(QImage img, qint64 captureMs = 0);

private slots:
    void slot_process();   // Worker 线程：从队列取包解码

private:
    bool init();
    void destroy();
    void ensureScaler(int width, int height, AVPixelFormat fmt);

    QThread* m_pWorkerThread = nullptr;

    // FFmpeg 资源
    AVCodecContext* m_pCodec = nullptr;
    AVFrame*        m_pFrame = nullptr;
    SwsContext*     m_pSwsCtx = nullptr;
    bool m_isReady = false;
    int  m_lastWidth  = 0;
    int  m_lastHeight = 0;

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
