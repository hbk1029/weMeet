#ifndef VIDEO_DECODER_H
#define VIDEO_DECODER_H

#include <QObject>
#include <QMutex>
#include <QQueue>
#include <QThread>
#include <QWaitCondition>
#include "video_frame.h"   // YuvFrame
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
}

class VideoDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoDecoder(QObject *parent = nullptr);
    ~VideoDecoder() override;
    bool init();
    void destroy();
    void reset();
    void pushPacket(const QByteArray& data, qint64 captureMs = 0,
                    unsigned int ssrc = 0);

    // 队列背压上限：最多积压 5 帧（25fps ≈ 200ms），超出则清空旧包等新关键帧
    static constexpr int MAX_QUEUE_SIZE = 5;

private:
    struct EncodedPacket {
        QByteArray data;
        qint64 captureMs = 0;
        unsigned int ssrc = 0;
    };

    AVCodecContext* m_pDecoder = nullptr;
    AVFrame*        m_pFrame   = nullptr;

    QMutex                m_mutex;
    QWaitCondition        m_cond;
    QQueue<EncodedPacket> m_queue;
    bool                  m_needKeyFrame = true;
    bool                  m_running      = false;

    QMutex   m_codecMutex;
    QThread* m_pDecodeThread = nullptr;

    void decodeLoop();
    void decodePacket(const EncodedPacket& pkt);
    void destroyCodec();

signals:
    void sig_decodedData(YuvFrame frame, int width, int height, qint64 captureMs,
                         unsigned int ssrc);
};

#endif
