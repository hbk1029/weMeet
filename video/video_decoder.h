#ifndef VIDEO_DECODER_H
#define VIDEO_DECODER_H

#include <QObject>
#include <QImage>
#include <QElapsedTimer>
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
#include "libswscale/swscale.h"
}

class VideoDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoDecoder(QObject *parent = nullptr);
    bool init(int width, int height);
    void destroy();

    // 追帧阈值：帧年龄超过此值（ms）触发丢弃模式，等待下一个 IDR
    static constexpr qint64 CATCHUP_LAG_MS = 200;

private:
    AVCodecContext* m_pDecoder = nullptr;
    AVFrame* m_pFrame = nullptr;
    uint8_t* m_pBuffer = nullptr;
    SwsContext* m_pScaler = nullptr;
    int m_width  = 0;
    int m_height = 0;
    bool m_hasIdr = false;        // 收到首个IDR后才开始解码
    qint64 m_pendingCaptureMs = 0;

    // ── 追帧（catch-up）状态 ──
    bool   m_catchUp = false;       // 是否在追帧模式（丢弃非 IDR 帧）
    qint64 m_lastCapMs = 0;         // 上一帧的 captureMs（发送端会话时钟，用于检测积压突发）
    qint64 m_lastWallMs = 0;        // 上一帧到达时的接收端系统时间 ms
    int    m_catchUpDropCount = 0;  // 追帧模式中丢弃的帧数
    QElapsedTimer m_wallClock;      // 单调时钟，替代 wallMs()

signals:
    void sig_decodedData(QImage frame, qint64 captureMs);

public slots:
    void slot_decode(const QByteArray& data, qint64 captureMs = 0);
    void slot_reset();  // 重置解码器+追帧状态
};

#endif
