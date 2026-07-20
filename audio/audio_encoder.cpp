#include "audio_encoder.h"
#include "tracelog.h"
#include <QDebug>

AudioEncoder::AudioEncoder(QObject *parent)
    : QObject{parent}, m_pEncoder(nullptr), m_samples(0), m_buffer(BUFFER_SIZE, Qt::Uninitialized)
{
}

AudioEncoder::~AudioEncoder()
{
    destroy();
}

bool AudioEncoder::init(int sampleRate, int samples, int channels, int bitrate)
{
    m_samples = samples;
    int err = 0;
    m_pEncoder = opus_encoder_create(sampleRate, channels, OPUS_APPLICATION_VOIP, &err);
    if (err != OPUS_OK) {
        qDebug() << "[AudioEncoder] 创建失败:" << opus_strerror(err);
        return false;
    }
    opus_encoder_ctl(m_pEncoder, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(m_pEncoder, OPUS_SET_INBAND_FEC(FEC_ENABLED));
    opus_encoder_ctl(m_pEncoder, OPUS_SET_PACKET_LOSS_PERC(FEC_LOSS));
    opus_encoder_ctl(m_pEncoder, OPUS_SET_VBR_CONSTRAINT(CVBR_ENABLED));
    return true;
}

void AudioEncoder::encode(QByteArray frame, qint64 captureMs)
{
    if (!m_pEncoder) return;
    if (frame.size() < m_samples * 2) return;

    int bytes = opus_encode(m_pEncoder,
                            (const opus_int16*)frame.constData(),
                            m_samples,
                            (unsigned char*)m_buffer.data(),
                            m_buffer.size());
    if (bytes < 0) {
        TRACE("AUDIO_ENC opus_encode FAIL: %d", bytes);
        return;
    }

    static int cnt = 0;
    if (++cnt % 50 == 0)
        TRACE("AUDIO_ENC ok #%d bytes=%d", cnt, bytes);
    Q_EMIT sig_encodedData(m_buffer.left(bytes), captureMs);
}

void AudioEncoder::destroy()
{
    if (m_pEncoder) {
        opus_encoder_destroy(m_pEncoder);
        m_pEncoder = nullptr;
    }
}
