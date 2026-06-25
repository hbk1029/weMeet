#include "opus_dec.h"
#include "tracelog.h"
#include <QDebug>

OpusDec::OpusDec(QObject *parent) : QObject(parent)
{
    int err;
    m_pDecoder.reset(opus_decoder_create(48000, 1, &err));
    if (err != OPUS_OK) {
        qDebug() << "[OpusDec] create failed:" << opus_strerror(err);
    }
}

OpusDec::~OpusDec() = default;

void OpusDec::slot_decode(QByteArray data, qint64 captureMs)
{
    m_callCount++;
    if (!m_pDecoder) {
        if (m_callCount <= 3) TRACE("OPUS_DEC_ERR no decoder");
        return;
    }
    if (data.isEmpty()) {
        if (m_callCount <= 3) TRACE("OPUS_DEC_ERR empty data");
        return;
    }
    performDecode(data, 0, captureMs);
}

void OpusDec::slot_decodeFec(QByteArray data, qint64 captureMs)
{
    if (!m_pDecoder || data.isEmpty()) return;
    performDecode(data, 1, captureMs);
}

void OpusDec::performDecode(const QByteArray& data, int fec, qint64 captureMs)
{
    opus_int16 buf[MAX_FRAME_SIZE];

    int samples = opus_decode(m_pDecoder.get(),
                              reinterpret_cast<const unsigned char*>(data.constData()),
                              data.size(),
                              buf, MAX_FRAME_SIZE, fec);

    if (samples < 0) {
        m_errCount++;
        if (m_errCount <= 3)
            TRACE("OPUS_DEC_ERR #%d err=%d len=%d fec=%d", m_errCount, samples, data.size(), fec);
        if (fec == 1) {
            // FEC 恢复失败，填入静音兜底
            Q_EMIT sig_decodedData(QByteArray(SILENCE_FRAME_BYTES, 0), captureMs);
        }
        return;
    }

    int bytes = samples * sizeof(opus_int16);
    m_frameCount++;
    if (m_frameCount <= 5 || m_frameCount % 100 == 0)
        TRACE("OPUS_DEC #%d opus=%dB -> pcm=%dB fec=%d", m_frameCount, data.size(), bytes, fec);

    QByteArray pcm(reinterpret_cast<const char*>(buf), bytes);
    Q_EMIT sig_decodedData(pcm, captureMs);
}
