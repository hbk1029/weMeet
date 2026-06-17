#include "opus_encoder.h"
#include "tracelog.h"
#include <QDebug>

OpusEncoder::OpusEncoder(QObject *parent) : QObject(parent),
    m_pEncoder(nullptr)
{
    int err;
    m_pEncoder = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
    if (err != OPUS_OK) {
        qDebug() << "Opus encoder create error:" << opus_strerror(err);
        return;
    }
    opus_encoder_ctl(m_pEncoder, OPUS_SET_BITRATE(32000));  // 显式 32kbps VoIP 语音码率
    opus_encoder_ctl(m_pEncoder, OPUS_SET_INBAND_FEC(1));   // 带内 FEC：解码端已实现丢包检测+双解码恢复
    opus_encoder_ctl(m_pEncoder, OPUS_SET_PACKET_LOSS_PERC(10));     // 告知编码器预期丢包率，影响码率分配策略
    // 预分配编码缓冲区，避免每帧 resize
    m_encodedBuffer.resize(4096);
}

OpusEncoder::~OpusEncoder()
{
    if (m_pEncoder) {
        opus_encoder_destroy(m_pEncoder);
        m_pEncoder = nullptr;
    }
}

void OpusEncoder::slot_encode(QByteArray pcmData)
{
    int len = pcmData.size();
    if (!m_pEncoder || len < 1920) {
        if (++m_encSkipCount <= 3)
            qDebug() << "[OPUS_ENC] skip: enc=" << (m_pEncoder!=nullptr) << " len=" << len;
        return;
    }

    int nbBytes = opus_encode(m_pEncoder,
                               (const opus_int16*)pcmData.constData(),
                               960,
                               (unsigned char*)m_encodedBuffer.data(),
                               m_encodedBuffer.size());
    if (nbBytes < 0) {
        qDebug() << "[OPUS_ENC] encode error:" << opus_strerror(nbBytes);
        return;
    }

    m_encCount++;
    if (m_encCount <= 3 || m_encCount % 100 == 0)
        TRACE("OPUS_ENC #%d pcm=%dB -> opus=%dB thread=%lu", m_encCount, len, nbBytes, GetCurrentThreadId());

    Q_EMIT sig_encodedData(m_encodedBuffer.left(nbBytes));  // left() 创建子集副本，防止悬空
}
