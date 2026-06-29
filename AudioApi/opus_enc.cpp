#include "opus_enc.h"
#include "tracelog.h"
#include <QDebug>

OpusEnc::OpusEnc(QObject *parent) : QObject(parent)
{
    int err;
    m_pEncoder.reset(opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err));
    if (err != OPUS_OK) {
        qDebug() << "[OpusEnc] create failed:" << opus_strerror(err);
        return;
    }
    opus_encoder_ctl(m_pEncoder.get(), OPUS_SET_BITRATE(32000));
    opus_encoder_ctl(m_pEncoder.get(), OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(m_pEncoder.get(), OPUS_SET_PACKET_LOSS_PERC(10));
    opus_encoder_ctl(m_pEncoder.get(), OPUS_SET_VBR_CONSTRAINT(1));

    m_buffer.resize(MAX_ENCODED_SIZE);
}

OpusEnc::~OpusEnc() = default;

void OpusEnc::slot_encode(QByteArray pcm)
{
    if (!m_pEncoder || pcm.size() < MIN_PCM_BYTES) {
        if (++m_skipCount <= 3)
            qDebug() << "[OpusEnc] skip: ready=" << (m_pEncoder != nullptr) << " len=" << pcm.size();
        return;
    }

    int bytes = opus_encode(m_pEncoder.get(),
                            reinterpret_cast<const opus_int16*>(pcm.constData()),
                            SAMPLES_PER_FRAME,
                            reinterpret_cast<unsigned char*>(m_buffer.data()),
                            m_buffer.size());
    if (bytes < 0) {
        qDebug() << "[OpusEnc] encode error:" << opus_strerror(bytes);
        return;
    }

    m_frameCount++;
    if (m_frameCount <= 3 || m_frameCount % 100 == 0)
        TRACE("OPUS_ENC #%d pcm=%dB -> opus=%dB", m_frameCount, pcm.size(), bytes);

    Q_EMIT sig_encodedData(m_buffer.left(bytes));
}
