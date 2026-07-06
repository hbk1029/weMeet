#include "simulcast_encoder.h"
#include "video_encoder.h"
#include "tracelog.h"
#include <QDebug>
#include <QMetaObject>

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

        auto encoder = make_unique<VideoEncoder>(nullptr);
        if (!encoder->init(layer.width, layer.height, layer.fps, layer.bitrate)) {
            qWarning() << "SimulcastEncoder: layer" << i << "init failed";
            return false;
        }

        // 同线程内直接转发信号（AutoConnection=Direct, 零开销）
        int layerIdx = i;
        connect(encoder.get(), &VideoEncoder::sig_encodedData, this,
                [this, layerIdx](QByteArray data, qint64 capMs) {
                    if (!m_started) return;

                    static int emitCount[3] = {};
                    int& cnt = emitCount[layerIdx];
                    if (++cnt % 50 == 0)
                        TRACE("SIMULCAST sig_encodedData layer=%d #%d len=%d capMs=%lld",
                              layerIdx, cnt, data.size(), capMs);
                    Q_EMIT sig_encodedData(data, layerIdx, capMs);
                });

        m_encoders.push_back(move(encoder));
    }

    // 创建工作线程, 所有编码器+自身移入
    m_pThread = new QThread(this);
    for (auto& enc : m_encoders) {
        enc->moveToThread(m_pThread);
    }
    this->moveToThread(m_pThread);
    m_pThread->start();

    qDebug() << "SimulcastEncoder: initialized" << cfg.layerCount << "layers, worker thread started";
    return true;
}

void SimulcastEncoder::destroy()
{
    stop();

    if (m_pThread) {
        m_pThread->quit();
        m_pThread->wait(3000);
        m_pThread = nullptr;
    }

    for (auto& enc : m_encoders) {
        if (enc) enc->destroy();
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

    // 投递到工作线程, QImage 隐式共享零拷贝
    QMetaObject::invokeMethod(this, [this, img, captureMs]() {
        static int encCount = 0;
        if (++encCount % 50 == 0)
            TRACE("SIMULCAST encode #%d layers=%d", encCount, m_config.layerCount);

        int layerCount = m_config.layerCount;
        bool tcpMode = m_tcpFallback.load();

        for (int i = 0; i < layerCount; i++) {
            if (tcpMode && i < layerCount - 1) continue;

            QImage frame;
            if (i == layerCount - 1) {
                frame = img;
            } else {
                frame = img.scaled(m_config.layers[i].width,
                                   m_config.layers[i].height,
                                   Qt::IgnoreAspectRatio,
                                   Qt::FastTransformation);
            }
            // 同线程直接调用, 无 invokeMethod 开销
            m_encoders[i]->slot_encode(frame, captureMs);
        }
    }, Qt::QueuedConnection);
}

void SimulcastEncoder::slot_requestKeyFrame()
{
    QMetaObject::invokeMethod(this, [this]() {
        for (auto& enc : m_encoders) {
            if (enc) enc->slot_requestKeyFrame();
        }
    }, Qt::QueuedConnection);
}

void SimulcastEncoder::slot_setTcpFallback(bool enabled)
{
    m_tcpFallback = enabled;
    qDebug() << "SimulcastEncoder: TCP fallback" << (enabled ? "enabled" : "disabled");
}

void SimulcastEncoder::setLayerBitrate(int layer, int bitrate)
{
    if (layer < 0 || layer >= (int)m_encoders.size()) return;

    QMetaObject::invokeMethod(this, [this, layer, bitrate]() {
        auto& enc = m_encoders[layer];
        if (enc) enc->slot_setBitrate(bitrate);
    }, Qt::QueuedConnection);
}
