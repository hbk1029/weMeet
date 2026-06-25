#pragma once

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

    static constexpr int SAMPLES_PER_FRAME   = 960;
    static constexpr int MAX_FRAME_SIZE      = 4096;
    static constexpr int SILENCE_FRAME_BYTES = SAMPLES_PER_FRAME * 2;

signals:
    void sig_decodedData(QByteArray pcm, qint64 captureMs);

public slots:
    void slot_decode(QByteArray data, qint64 captureMs = 0);
    void slot_decodeFec(QByteArray data, qint64 captureMs = 0);

private:
    // fec=0 正常解码 / fec=1 从前一帧冗余恢复丢失帧
    void performDecode(const QByteArray& data, int fec, qint64 captureMs);

    std::unique_ptr<::OpusDecoder, decltype(&opus_decoder_destroy)> m_pDecoder{nullptr, opus_decoder_destroy};
    int m_callCount = 0;
    int m_errCount  = 0;
    int m_frameCount = 0;
};
