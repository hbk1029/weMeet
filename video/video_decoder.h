#ifndef VIDEO_DECODER_H
#define VIDEO_DECODER_H

#include <QObject>
#include <QElapsedTimer>
#include <QThread>
#include "opengl_render.h"   // YuvFrame
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
}

class VideoDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoDecoder(QObject *parent = nullptr);
    bool init(int width, int height);
    void destroy();
    void submitDecode(const QByteArray& data, qint64 captureMs = 0,
                      unsigned int ssrc = 0);

    // 追帧阈值：帧年龄超过此值（ms）触发丢弃模式，等待下一个 IDR
    static constexpr qint64 CATCHUP_LAG_MS = 200;

private:
    AVCodecContext* m_pDecoder = nullptr;
    AVFrame*        m_pFrame   = nullptr;

    // ── 追帧（catch-up）状态 ──
    bool       m_hasIdr     = false;
    bool       m_catchUp    = false;
    qint64     m_lastCapMs  = 0;
    qint64     m_lastWallMs = 0;
    int        m_catchUpDropCount = 0;
    QElapsedTimer m_wallClock;
    qint64     m_pendingCaptureMs = 0;
    unsigned int m_pendingSsrc = 0;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    QThread*   m_pDecodeThread = nullptr;
#endif

    void destroyCodec();

signals:
    void sig_decodedData(YuvFrame frame, int width, int height, qint64 captureMs,
                         unsigned int ssrc);

public slots:
    void slot_decode(const QByteArray& data, qint64 captureMs = 0,
                     unsigned int ssrc = 0);
    void slot_reset();
};

#endif
