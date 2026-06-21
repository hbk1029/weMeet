#ifndef OPUS_ENCODER_H
#define OPUS_ENCODER_H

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

signals:
    void sig_encodedData(const QByteArray& data);  // QByteArray 跨线程安全深拷贝

public slots:
    void slot_encode(QByteArray pcmData);

private:
    std::unique_ptr<::OpusEncoder, decltype(&opus_encoder_destroy)> m_pEncoder{nullptr, opus_encoder_destroy};
    QByteArray m_encodedBuffer;  // 编码缓冲区，生命周期与对象一致，跨线程信号安全
    int m_encSkipCount = 0;
    int m_encCount = 0;
};

#endif // OPUS_ENCODER_H
