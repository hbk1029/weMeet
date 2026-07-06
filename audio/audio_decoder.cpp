#include "audio_decoder.h"
#include "tracelog.h"

AudioDecoder::AudioDecoder(QObject *parent) : QObject{parent},
    m_pDecoder(nullptr), m_buffer(BUFFER_SIZE, Qt::Uninitialized) {

}

AudioDecoder::~AudioDecoder()
{
    destroy();
}

bool AudioDecoder::init(int sampleRate, int channels)
{
    // 创建Opus解码器
    int err = 0;
    m_pDecoder = opus_decoder_create(sampleRate, channels, &err);
    if (err != OPUS_OK) {
        TRACE("OPUSDEC create FAIL: err=%d", err);
        return false;
    }
    return true;
}

void AudioDecoder::destroy()
{
    if (m_pDecoder) {
        opus_decoder_destroy(m_pDecoder);
        m_pDecoder = nullptr;
    }
}

void AudioDecoder::slot_decode(const QByteArray data)
{
    // 判空
    if (!m_pDecoder || data.isEmpty()) {
        return;
    }
    // 进行opus解码
    int samples = opus_decode(m_pDecoder, (const unsigned char*)data.constData(), data.size(),
                              (opus_int16*)m_buffer.data(), BUFFER_SIZE / sizeof(opus_int16), 0);
    if (samples < 0) {
        TRACE("OPUSDEC decode FAIL: err=%d len=%d", samples, data.size());
        return;
    }
    // 发解码帧
    int bytes = samples * sizeof(opus_int16);
    Q_EMIT sig_decodedData(m_buffer.left(bytes));
}
