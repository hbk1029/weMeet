#include "simulcast_encoder.h"
#include "video_encoder.h"
#include "tracelog.h"
#include <QDebug>
#include <QMetaObject>
#include <QMutexLocker>
using namespace std;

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

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    {
        QMutexLocker lock(&m_pendingMutex);
        m_pendingFrame = QImage();
        m_pendingCaptureMs = 0;
    }
#endif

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

void SimulcastEncoder::slot_encodeFrameWithMs(QImage img, qint64 captureMs)
{
    if (!m_started || m_encoders.empty()) return;

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    bool shouldSchedule = false;
    {
        QMutexLocker lock(&m_pendingMutex);
        if (!m_pendingFrame.isNull()) ++m_coalescedFrames;
        m_pendingFrame = img;
        m_pendingCaptureMs = captureMs;
        if (!m_encodeScheduled) {
            m_encodeScheduled = true;
            shouldSchedule = true;
        }
    }
    if (shouldSchedule) {
        QMetaObject::invokeMethod(this, [this]() { drainPendingFrames(); },
                                  Qt::QueuedConnection);
    }
#else
    // 投递到工作线程, QImage 隐式共享零拷贝
    QMetaObject::invokeMethod(this, [this, img, captureMs]() {
        encodeFrameNow(img, captureMs);
    }, Qt::QueuedConnection);
#endif
}

void SimulcastEncoder::encodeFrameNow(const QImage& img, qint64 captureMs)
{
        static int encCount = 0;
        if (++encCount % 50 == 0)
            TRACE("SIMULCAST encode #%d layers=%d", encCount, m_config.layerCount);

        int layerCount = m_config.layerCount;

        for (int i = 0; i < layerCount; i++) {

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
}

#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
void SimulcastEncoder::drainPendingFrames()
{
    while (m_started) {
        QImage image;
        qint64 captureMs = 0;
        quint64 coalesced = 0;
        {
            QMutexLocker lock(&m_pendingMutex);
            if (m_pendingFrame.isNull()) {
                m_encodeScheduled = false;
                return;
            }
            image = m_pendingFrame;
            captureMs = m_pendingCaptureMs;
            m_pendingFrame = QImage();
            coalesced = m_coalescedFrames;
        }
        if (coalesced > 0 && coalesced % 30 == 0)
            TRACE("SIMULCAST coalesced stale inputs=%llu", coalesced);
        encodeFrameNow(image, captureMs);
    }

    QMutexLocker lock(&m_pendingMutex);
    m_pendingFrame = QImage();
    m_encodeScheduled = false;
}
#endif

void SimulcastEncoder::slot_requestKeyFrame()
{
    QMetaObject::invokeMethod(this, [this]() {
        for (auto& enc : m_encoders) {
            if (enc) enc->slot_requestKeyFrame();
        }
    }, Qt::QueuedConnection);
}

void SimulcastEncoder::setLayerBitrate(int layer, int bitrate)
{
    if (layer < 0 || layer >= (int)m_encoders.size()) return;

    QMetaObject::invokeMethod(this, [this, layer, bitrate]() {
        auto& enc = m_encoders[layer];
        if (enc) enc->slot_setBitrate(bitrate);
    }, Qt::QueuedConnection);
}
