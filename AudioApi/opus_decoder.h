#ifndef OPUS_DECODER_H
#define OPUS_DECODER_H

#include <QObject>

extern "C" {
#include <opus/opus.h>
}

class OpusDecoder : public QObject
{
    Q_OBJECT
public:
    explicit OpusDecoder(QObject *parent = nullptr);
    ~OpusDecoder();

signals:
    // captureMs: 发送端采集时间戳，透传到播放队列用于音视频同步+FEC 帧时间戳估算
    void sig_decodedData(QByteArray pcm, qint64 captureMs);

public slots:
    void slot_decode(QByteArray data, qint64 captureMs = 0);
    // FEC 丢包恢复：用当前包中嵌入的前一帧冗余数据重建丢失帧（opus_decode fec=1）
    void slot_decodeFec(QByteArray data, qint64 captureMs = 0);

private:
    ::OpusDecoder* m_decoder;
    int m_decCallCount = 0;
    int m_decErrCount = 0;
    int m_decCount = 0;
    qint64 m_pendingCaptureMs = 0;  // slot_decode/slot_decodeFec 设入，emit 时带出
};

#endif // OPUS_DECODER_H
