#pragma once

#include <QByteArray>

extern "C" {
#include <opus.h>
}

class AudioDecoder
{
public:
    static constexpr int MAX_SAMPLES  = 2048;
    static constexpr int SAMPLE_BYTES = sizeof(opus_int16);

    AudioDecoder();
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    bool init(int sampleRate, int samples, int channels = 1);
    void destroy();
    QByteArray decode(const QByteArray& data);
    QByteArray decodePlc();

private:
    OpusDecoder* m_decoder = nullptr;
    int m_samples = 0;
    QByteArray m_buffer;
};
