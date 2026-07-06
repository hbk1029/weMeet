#ifndef AUDIO_DECODER_H
#define AUDIO_DECODER_H

#include <QObject>
extern "C" {
#include <opus/opus.h>
}

class AudioDecoder : public QObject
{
    Q_OBJECT
public:
    explicit AudioDecoder(QObject *parent = nullptr);
    ~AudioDecoder();
    bool init(int sampleRate, int channels = 1);
    void destroy();

    static constexpr int BUFFER_SIZE = 4096;

private:
    OpusDecoder* m_pDecoder;
    QByteArray m_buffer;

signals:
    void sig_decodedData(QByteArray frame);

public slots:
    void slot_decode(const QByteArray data);
};

#endif // AUDIO_DECODER_H
