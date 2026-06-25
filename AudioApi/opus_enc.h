#pragma once

#include <QObject>
#include <memory>

extern "C" {
#include <opus/opus.h>
}

class OpusEnc : public QObject
{
    Q_OBJECT
public:
    explicit OpusEnc(QObject *parent = nullptr);
    ~OpusEnc();

    static constexpr int SAMPLES_PER_FRAME = 960;
    static constexpr int MIN_PCM_BYTES     = SAMPLES_PER_FRAME * 2;  // S16 = 2 字节
    static constexpr int MAX_ENCODED_SIZE  = 4096;

signals:
    void sig_encodedData(const QByteArray& data);

public slots:
    void slot_encode(QByteArray pcm);

private:
    std::unique_ptr<::OpusEncoder, decltype(&opus_encoder_destroy)> m_pEncoder{nullptr, opus_encoder_destroy};
    QByteArray m_buffer;  // 预分配编码缓冲
    int m_skipCount = 0;
    int m_frameCount = 0;
};
