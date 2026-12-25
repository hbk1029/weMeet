#ifndef AUDIO_ENCODER_H
#define AUDIO_ENCODER_H

#include <QObject>
extern "C" {
#include <opus.h>
}

class AudioEncoder : public QObject
{
    Q_OBJECT
public:
    explicit AudioEncoder(QObject *parent = nullptr);
    ~AudioEncoder();
    bool init(int sampleRate, int samples, int channels = 1, int bitrate = 32000);
    void encode(QByteArray frame, qint64 captureMs = 0);
    void destroy();

    static constexpr int SAMPLE_BYTES  = sizeof(opus_int16);
    static constexpr int BUFFER_SIZE   = 4096;
    static constexpr int FEC_ENABLED   = 1;
    static constexpr int FEC_LOSS      = 10;
    static constexpr int CVBR_ENABLED  = 1;

private:
    OpusEncoder* m_pEncoder;
    int m_samples;
    QByteArray m_buffer;

signals:
    void sig_encodedData(QByteArray data, qint64 captureMs);
};

#endif // AUDIO_ENCODER_H
