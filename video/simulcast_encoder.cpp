#include "simulcast_encoder.h"
#include "video_encoder.h"
#include "sei_timestamp.h"
#include "tracelog.h"
#include <QDebug>
#include <QMetaObject>
#include <vector>
#include <cstring>

namespace {

// 对 payload 做防竞争处理：每遇到 00 00 后接 00/01/02/03，在中间插入 0x03
std::vector<uint8_t> addEmulationPrevention(const uint8_t* data, int len)
{
    std::vector<uint8_t> out;
    out.reserve(len + len / 128);
    int zeroRun = 0;
    for (int i = 0; i < len; ++i) {
        if (zeroRun == 2 && data[i] <= 0x03) {
            out.push_back(0x03);
            zeroRun = 0;
        }
        out.push_back(data[i]);
        zeroRun = (data[i] == 0x00) ? zeroRun + 1 : 0;
    }
    return out;
}

// 构造 SEI NALU：起始码 + NAL头 + payloadType=5 + payloadSize + UUID + captureMs(大端)
std::vector<uint8_t> buildSeiNalu(int64_t captureMs)
{
    // 原始 payload：UUID(16B) + captureMs(8B 大端)
    uint8_t raw[24];
    memcpy(raw, SEI_UUID, 16);
    for (int i = 7; i >= 0; --i)
        raw[16 + (7 - i)] = static_cast<uint8_t>((captureMs >> (i * 8)) & 0xFF);

    // 防竞争处理
    std::vector<uint8_t> safe = addEmulationPrevention(raw, sizeof(raw));

    // 计算 payloadSize 变长编码的字节数
    int sz = static_cast<int>(safe.size());
    int sizeBytes = (sz < 128) ? 1 : 2;

    std::vector<uint8_t> nalu(4 + 1 + 1 + sizeBytes + safe.size() + 1);
    int pos = 0;

    nalu[pos++] = 0x00; nalu[pos++] = 0x00;
    nalu[pos++] = 0x00; nalu[pos++] = 0x01;   // 起始码
    nalu[pos++] = 0x06;                         // NAL type=6 (SEI)
    nalu[pos++] = 0x05;                         // payloadType=5 (user_data_unregistered)

    if (sz < 128) {
        nalu[pos++] = static_cast<uint8_t>(sz);
    } else {
        nalu[pos++] = static_cast<uint8_t>((sz & 0x7F) | 0x80);
        nalu[pos++] = static_cast<uint8_t>(sz >> 7);
    }

    memcpy(&nalu[pos], safe.data(), safe.size());
    pos += safe.size();
    nalu[pos++] = 0x80;  // RBSP 尾部

    return nalu;
}

} // namespace

SimulcastEncoder::SimulcastEncoder(QObject* parent)
    : QObject(parent)
{
}

SimulcastEncoder::~SimulcastEncoder()
{
    destroy();
}

bool SimulcastEncoder::init(const SimulcastConfig& cfg)
{
    m_config = cfg;

    for (int i = 0; i < cfg.layerCount; i++) {
        const auto& layer = cfg.layers[i];

        // 创建编码器实例(无parent, VideoEncoder::init内会moveToThread)
        auto encoder = make_unique<VideoEncoder>(nullptr);
        if (!encoder->init(layer.width, layer.height, layer.fps, layer.bitrate)) {
            qWarning() << "SimulcastEncoder: layer" << i << "init failed";
            return false;
        }

        // 连接编码完成信号, lambda捕获layer索引
        int layerIdx = i;
        connect(encoder.get(), &VideoEncoder::sig_encodedData, this,
                [this, layerIdx](QByteArray data, qint64 capMs) {
                    if (!m_started) { TRACE("SIMULCAST sig dropped: not started"); return; }

                    // 将采集时间戳以 SEI 形式嵌入码流（capMs 随帧穿越编码线程，无竞争）
                    std::vector<uint8_t> sei = buildSeiNalu(capMs);
                    data.prepend(reinterpret_cast<const char*>(sei.data()), sei.size());

                    static int emitCount[3] = {};
                    int& cnt = emitCount[layerIdx];
                    if (++cnt % 50 == 0)
                        TRACE("SIMULCAST sig_encodedData layer=%d #%d len=%d capMs=%lld",
                              layerIdx, cnt, data.size(), capMs);
                    Q_EMIT sig_encodedData(data, layerIdx, capMs);
                }, Qt::QueuedConnection);

        m_encoders.push_back(move(encoder));
    }

    qDebug() << "SimulcastEncoder: initialized" << cfg.layerCount << "layers";
    return true;
}

void SimulcastEncoder::destroy()
{
    stop();

    for (auto& enc : m_encoders) {
        if (enc) {
            enc->destroy();
        }
    }
    m_encoders.clear();
}

void SimulcastEncoder::start()
{
    m_started = true;
}

void SimulcastEncoder::stop()
{
    m_started = false;
}

void SimulcastEncoder::slot_encodeFrame(QImage img)
{
    slot_encodeFrameWithMs(img, 0);
}

void SimulcastEncoder::slot_encodeFrameWithMs(QImage img, qint64 captureMs)
{
    if (!m_started || m_encoders.empty()) return;

    static int encCount = 0;
    if (++encCount % 50 == 0)
        TRACE("SIMULCAST encode #%d layers=%d started=%d", encCount, m_config.layerCount, (int)m_started.load());

    int layerCount = m_config.layerCount;
    bool tcpMode = m_tcpFallback.load();

    for (int i = 0; i < layerCount; i++) {
        // TCP降级: 只发高层(layer=最高层), 跳过低层节省CPU
        if (tcpMode && i < layerCount - 1) continue;

        QImage frame;
        if (i == layerCount - 1) {
            // 最高层: 原分辨率直送
            frame = img;
        } else {
            // 低层: 缩放到目标分辨率
            frame = img.scaled(m_config.layers[i].width,
                               m_config.layers[i].height,
                               Qt::IgnoreAspectRatio,
                               Qt::FastTransformation);
        }

        // 跨线程调用编码器, captureMs 随帧穿越（消除 m_currentCaptureMs 竞争）
        QMetaObject::invokeMethod(m_encoders[i].get(), "slot_encode",
                                  Qt::QueuedConnection,
                                  Q_ARG(QImage, frame),
                                  Q_ARG(qint64, captureMs));
    }
}

void SimulcastEncoder::slot_requestKeyFrame()
{
    for (auto& enc : m_encoders) {
        if (enc) {
            QMetaObject::invokeMethod(enc.get(), "slot_requestKeyFrame",
                                      Qt::QueuedConnection);
        }
    }
}

void SimulcastEncoder::slot_setTcpFallback(bool enabled)
{
    m_tcpFallback = enabled;
    qDebug() << "SimulcastEncoder: TCP fallback" << (enabled ? "enabled" : "disabled");
}

void SimulcastEncoder::setLayerBitrate(int layer, int bitrate)
{
    if (layer < 0 || layer >= (int)m_encoders.size()) return;
    auto& enc = m_encoders[layer];
    if (enc) {
        QMetaObject::invokeMethod(enc.get(), "slot_setBitrate",
                                  Qt::QueuedConnection,
                                  Q_ARG(int, bitrate));
    }
}
