#ifndef OPUS_DECODER_H
#define OPUS_DECODER_H

#include <QObject>
#include <memory>

extern "C" {
#include <opus/opus.h>
}

class OpusDec : public QObject
{
    Q_OBJECT
public:
    explicit OpusDec(QObject *parent = nullptr);
    ~OpusDec();

signals:
    // captureMs: 发送端采集时间戳，透传到播放队列用于音视频同步+FEC 帧时间戳估算
    void sig_decodedData(QByteArray pcm, qint64 captureMs);

public slots:
    void slot_decode(QByteArray data, qint64 captureMs = 0);
    // FEC 丢包恢复：用当前包中嵌入的前一帧冗余数据重建丢失帧（opus_decode fec=1）
    void slot_decodeFec(QByteArray data, qint64 captureMs = 0);

private:
    std::unique_ptr<::OpusDecoder, decltype(&opus_decoder_destroy)> m_decoder{nullptr, opus_decoder_destroy};
    int m_decCallCount = 0;
    int m_decErrCount = 0;
    int m_decCount = 0;
};

#endif // OPUS_DECODER_H
