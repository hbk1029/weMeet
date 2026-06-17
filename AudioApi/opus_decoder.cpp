#include "opus_decoder.h"
#include "tracelog.h"
#include <QDebug>

OpusDecoder::OpusDecoder(QObject *parent) : QObject(parent), m_decoder(nullptr)
{
    int err;
    m_decoder = opus_decoder_create(48000, 1, &err);
    if (err != OPUS_OK) {
        qDebug() << "opus_decoder_create failed:" << opus_strerror(err);
    }
}

OpusDecoder::~OpusDecoder()
{
    if (m_decoder) {
        opus_decoder_destroy(m_decoder);
        m_decoder = nullptr;
    }
}

void OpusDecoder::slot_decode(QByteArray data, qint64 captureMs)
{
    m_decCallCount++;
    if (!m_decoder) {
        if (m_decCallCount <= 3) TRACE("OPUS_DEC_ERR no decoder");
        return;
    }
    if (data.isEmpty()) {
        if (m_decCallCount <= 3) TRACE("OPUS_DEC_ERR empty data");
        return;
    }

    opus_int16 decodedData[4096];
    int frameSizeDecoded = opus_decode(m_decoder,
                                       (const unsigned char*)data.constData(),
                                       data.size(),
                                       decodedData,
                                       sizeof(decodedData) / sizeof(decodedData[0]),
                                       0);
    if (frameSizeDecoded < 0) {
        m_decErrCount++;
        if (m_decErrCount <= 3)
            TRACE("OPUS_DEC_ERR #%d err=%d len=%d", m_decErrCount, frameSizeDecoded, data.size());
        return;
    }

    int pcmLen = frameSizeDecoded * sizeof(opus_int16);
    m_decCount++;
    if (m_decCount <= 5 || m_decCount % 100 == 0)
        TRACE("OPUS_DEC #%d opus=%dB -> pcm=%dB thread=%lu", m_decCount, data.size(), pcmLen, GetCurrentThreadId());
    QByteArray pcm(reinterpret_cast<const char*>(decodedData), pcmLen);
    m_pendingCaptureMs = captureMs;
    Q_EMIT sig_decodedData(pcm, captureMs);
}

void OpusDecoder::slot_decodeFec(QByteArray data, qint64 captureMs)
{
    if (!m_decoder || data.isEmpty()) return;

    opus_int16 decodedData[4096];
    // fec=1：从当前包中提取上一帧的低码率副本，恢复丢失帧的 PCM
    int frameSizeDecoded = opus_decode(m_decoder,
                                       (const unsigned char*)data.constData(),
                                       data.size(),
                                       decodedData,
                                       sizeof(decodedData) / sizeof(decodedData[0]),
                                       1);
    if (frameSizeDecoded < 0) {
        // FEC 恢复失败（包中无有效 FEC 数据或编码器未开启 FEC），填入静音
        TRACE("OPUS_DEC_FEC_ERR err=%d len=%d", frameSizeDecoded, data.size());
        Q_EMIT sig_decodedData(QByteArray(1920, 0), captureMs);
        return;
    }

    int pcmLen = frameSizeDecoded * sizeof(opus_int16);
    QByteArray pcm(reinterpret_cast<const char*>(decodedData), pcmLen);
    TRACE("OPUS_DEC_FEC recovered pcm=%dB capMs=%lld", pcmLen, captureMs);
    Q_EMIT sig_decodedData(pcm, captureMs);
}
