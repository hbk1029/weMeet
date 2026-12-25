#include "audio_decoder.h"
#include "common/trace_log.h"

AudioDecoder::AudioDecoder()
    : m_buffer(MAX_SAMPLES * SAMPLE_BYTES, Qt::Uninitialized)
{
}

AudioDecoder::~AudioDecoder()
{
    destroy();
}

bool AudioDecoder::init(int sampleRate, int samples, int channels)
{
    if (samples <= 0 || samples > MAX_SAMPLES) {
        TRACE("OPUSDEC invalid samples=%d", samples);
        return false;
    }
    destroy();

    int err = 0;
    m_decoder = opus_decoder_create(sampleRate, channels, &err);
    if (err != OPUS_OK) {
        TRACE("OPUSDEC create FAIL: err=%d", err);
        m_decoder = nullptr;
        return false;
    }
    m_samples = samples;
    return true;
}

void AudioDecoder::destroy()
{
    if (m_decoder) {
        opus_decoder_destroy(m_decoder);
        m_decoder = nullptr;
    }
    m_samples = 0;
}

QByteArray AudioDecoder::decode(const QByteArray& data)
{
    if (!m_decoder || data.isEmpty()) {
        return {};
    }
    const int samples = opus_decode(
        m_decoder, reinterpret_cast<const unsigned char*>(data.constData()), data.size(),
        reinterpret_cast<opus_int16*>(m_buffer.data()), MAX_SAMPLES, 0);
    if (samples < 0) {
        TRACE("OPUSDEC decode FAIL: err=%d len=%d", samples, data.size());
        return {};
    }
    return m_buffer.left(samples * SAMPLE_BYTES);
}

QByteArray AudioDecoder::decodePlc()
{
    if (!m_decoder) {
        return {};
    }
    // Opus 约定：输入传 nullptr/0 即触发 PLC，按上一帧特征补出 m_samples 个采样点
    const int samples = opus_decode(
        m_decoder, nullptr, 0,
        reinterpret_cast<opus_int16*>(m_buffer.data()), m_samples, 0);
    if (samples < 0) {
        TRACE("OPUSDEC plc FAIL: err=%d", samples);
        return {};
    }
    return m_buffer.left(samples * SAMPLE_BYTES);
}
