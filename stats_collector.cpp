#include "stats_collector.h"
#include <QJsonObject>
#include <QJsonDocument>
#include <QDebug>
#include <QDateTime>
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
#include <QBuffer>
#include <QDir>
#include <QMutexLocker>
#endif

bool StatsCollector::s_enabled = false;

StatsCollector* StatsCollector::instance()
{
    static StatsCollector inst;
    return &inst;
}

void StatsCollector::start(const QString& filePath)
{
    if (!s_enabled) return;
    m_file.setFileName(filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        qWarning() << "[StatsCollector] 无法创建文件:" << filePath;
        return;
    }
    m_stream.setDevice(&m_file);
    m_clock.start();

    connect(&m_timer, &QTimer::timeout, this, &StatsCollector::tick);
    m_timer.start(1000);
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    openQualityArtifacts();
#endif

    qDebug() << "[StatsCollector] 会话开始:" << filePath;
}

void StatsCollector::stop()
{
    if (!s_enabled) return;
    m_timer.stop();
    m_timer.disconnect(this);
    if (m_file.isOpen()) {
        m_stream.flush();
        m_file.close();
    }
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    closeQualityArtifacts();
#endif
    qDebug() << "[StatsCollector] 会话结束";
}

// ──── 信号计数槽 ────

void StatsCollector::countSentAudio(const QByteArray& data, qint64 /*captureMs*/)
{
    m_audioSent.packets++;
    m_audioSent.bytes += data.size();
}

void StatsCollector::countReceivedAudio(const QByteArray& data, unsigned int /*ssrc*/, qint64 /*captureMs*/)
{
    m_audioRecv.packets++;
    m_audioRecv.bytes += data.size();
}

void StatsCollector::countSentVideo(const QByteArray& data, int videoSource)
{
    if (videoSource == 0) { // STREAM_CAMERA
        m_cameraSent.packets++;
        m_cameraSent.bytes += data.size();
    } else { // STREAM_SCREEN
        m_screenSent.packets++;
        m_screenSent.bytes += data.size();
    }
}

void StatsCollector::countCameraFrame(YuvFrame frame, int w, int h, qint64 captureMs,
                                      unsigned int ssrc)
{
    Q_UNUSED(ssrc);
    m_cameraRecv.packets++;
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    recordDecodedQualityFrame(m_degCamera, frame, w, h, captureMs);
#else
    Q_UNUSED(frame);
    Q_UNUSED(w);
    Q_UNUSED(h);
    Q_UNUSED(captureMs);
#endif
}

void StatsCollector::countScreenFrame(YuvFrame frame, int w, int h, qint64 captureMs,
                                      unsigned int ssrc)
{
    Q_UNUSED(ssrc);
    m_screenRecv.packets++;
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    recordDecodedQualityFrame(m_degScreen, frame, w, h, captureMs);
#else
    Q_UNUSED(frame);
    Q_UNUSED(w);
    Q_UNUSED(h);
    Q_UNUSED(captureMs);
#endif
}

#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS

namespace {
// Full frame timelines remain per-frame; one lossless image per second is
// sufficient for PSNR/SSIM while avoiding observer-induced UI stalls.
constexpr qint64 kQualitySamplePeriodMs = 1000;
}

bool StatsCollector::openQualitySink(QualityVideoSink& sink, const QString& stem)
{
    const QDir dir(m_qualityArtifactDir);
    sink.imageFile.setFileName(dir.filePath(stem + QStringLiteral(".bin")));
    sink.indexFile.setFileName(dir.filePath(stem + QStringLiteral(".tsv")));
    sink.timelineFile.setFileName(dir.filePath(stem + QStringLiteral("_frames.tsv")));
    if (!sink.imageFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || !sink.indexFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)
            || !sink.timelineFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        qWarning() << "[StatsCollector] 无法创建质量采样文件:" << stem;
        return false;
    }
    sink.indexStream.setDevice(&sink.indexFile);
    sink.timelineStream.setDevice(&sink.timelineFile);
    sink.indexStream << "capture_ms\toffset\tsize\twidth\theight\tarrival_ms\n";
    sink.timelineStream << "capture_ms\tarrival_ms\twidth\theight\n";
    sink.lastSampleBucket = -1;
    return true;
}

void StatsCollector::openQualityArtifacts()
{
    if (m_qualityArtifactDir.isEmpty()) return;
    if (!QDir().mkpath(m_qualityArtifactDir)) {
        qWarning() << "[StatsCollector] 无法创建质量采样目录:" << m_qualityArtifactDir;
        return;
    }
    m_qualityClock.start();
    openQualitySink(m_refCamera, QStringLiteral("ref_camera"));
    openQualitySink(m_refScreen, QStringLiteral("ref_screen"));
    openQualitySink(m_degCamera, QStringLiteral("deg_camera"));
    openQualitySink(m_degScreen, QStringLiteral("deg_screen"));

    m_qualityEncodeThread = new QThread();
    m_qualityEncodeWorker = new QObject();
    m_qualityEncodeWorker->moveToThread(m_qualityEncodeThread);
    connect(m_qualityEncodeThread, &QThread::finished,
            m_qualityEncodeWorker, &QObject::deleteLater);
    m_qualityEncodeThread->start();
}

void StatsCollector::closeQualityArtifacts()
{
    // FIFO barrier: when this no-op runs, every queued conversion/PNG job has
    // produced its result. Append those results before closing the files.
    if (m_qualityEncodeWorker && m_qualityEncodeThread
            && m_qualityEncodeThread->isRunning()) {
        QMetaObject::invokeMethod(m_qualityEncodeWorker, []() {},
                                  Qt::BlockingQueuedConnection);
    }
    flushEncodedQualitySamples();

    if (m_qualityEncodeThread) {
        m_qualityEncodeThread->quit();
        m_qualityEncodeThread->wait(5000);
        delete m_qualityEncodeThread;
        m_qualityEncodeThread = nullptr;
        m_qualityEncodeWorker = nullptr;
    }

    QualityVideoSink* sinks[] = {&m_refCamera, &m_refScreen, &m_degCamera, &m_degScreen};
    for (QualityVideoSink* sink : sinks) {
        if (sink->indexFile.isOpen()) {
            sink->indexStream.flush();
            sink->indexFile.close();
        }
        if (sink->timelineFile.isOpen()) {
            sink->timelineStream.flush();
            sink->timelineFile.close();
        }
        if (sink->imageFile.isOpen()) sink->imageFile.close();
        sink->lastSampleBucket = -1;
    }
}

void StatsCollector::recordQualityFrame(QualityVideoSink& sink, const QImage& frame,
                                        int width, int height, qint64 captureMs)
{
    if (!sink.timelineFile.isOpen() || frame.isNull() || captureMs < 0) return;
    const qint64 arrivalMs = m_qualityClock.isValid() ? m_qualityClock.elapsed() : -1;
    sink.timelineStream << captureMs << '\t' << arrivalMs << '\t'
                        << width << '\t' << height << '\n';

    const qint64 bucket = captureMs / kQualitySamplePeriodMs;
    if (bucket == sink.lastSampleBucket || !sink.imageFile.isOpen()) return;
    sink.lastSampleBucket = bucket;

    enqueueQualitySample(sink, frame, width, height, captureMs, arrivalMs);
}

void StatsCollector::recordDecodedQualityFrame(QualityVideoSink& sink, const YuvFrame& frame,
                                               int width, int height, qint64 captureMs)
{
    if (!sink.timelineFile.isOpen() || captureMs < 0) return;
    const qint64 arrivalMs = m_qualityClock.isValid() ? m_qualityClock.elapsed() : -1;
    sink.timelineStream << captureMs << '\t' << arrivalMs << '\t'
                        << width << '\t' << height << '\n';

    const qint64 bucket = captureMs / kQualitySamplePeriodMs;
    if (bucket == sink.lastSampleBucket || !sink.imageFile.isOpen()) return;
    sink.lastSampleBucket = bucket;
    enqueueDecodedQualitySample(sink, frame, width, height, captureMs, arrivalMs);
}

namespace {
bool encodeQualityPng(const QImage& frame, QByteArray& png)
{
    if (frame.isNull()) return false;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !frame.save(&buffer, "PNG")) {
        return false;
    }
    return true;
}
}

void StatsCollector::enqueueQualitySample(QualityVideoSink& sink, const QImage& frame,
                                          int width, int height, qint64 captureMs,
                                          qint64 arrivalMs)
{
    if (!m_qualityEncodeWorker || frame.isNull()) return;
    QualityVideoSink* sinkPtr = &sink;
    QMetaObject::invokeMethod(m_qualityEncodeWorker,
        [this, sinkPtr, frame, width, height, captureMs, arrivalMs]() {
            EncodedQualitySample sample;
            sample.sink = sinkPtr;
            sample.width = width;
            sample.height = height;
            sample.captureMs = captureMs;
            sample.arrivalMs = arrivalMs;
            if (!encodeQualityPng(frame, sample.png)) {
                qWarning() << "[StatsCollector] PNG 质量采样编码失败";
                return;
            }
            QMutexLocker lock(&m_qualityResultMutex);
            m_encodedQualitySamples.enqueue(std::move(sample));
        }, Qt::QueuedConnection);
}

void StatsCollector::enqueueDecodedQualitySample(QualityVideoSink& sink,
                                                 const YuvFrame& frame,
                                                 int width, int height,
                                                 qint64 captureMs, qint64 arrivalMs)
{
    if (!m_qualityEncodeWorker) return;
    QualityVideoSink* sinkPtr = &sink;
    QMetaObject::invokeMethod(m_qualityEncodeWorker,
        [this, sinkPtr, frame, width, height, captureMs, arrivalMs]() {
            EncodedQualitySample sample;
            sample.sink = sinkPtr;
            sample.width = width;
            sample.height = height;
            sample.captureMs = captureMs;
            sample.arrivalMs = arrivalMs;
            const QImage image = OpenGLRenderer::yuvToQImage(frame, width, height);
            if (!encodeQualityPng(image, sample.png)) {
                qWarning() << "[StatsCollector] PNG 质量采样编码失败";
                return;
            }
            QMutexLocker lock(&m_qualityResultMutex);
            m_encodedQualitySamples.enqueue(std::move(sample));
        }, Qt::QueuedConnection);
}

void StatsCollector::flushEncodedQualitySamples()
{
    QQueue<EncodedQualitySample> ready;
    {
        QMutexLocker lock(&m_qualityResultMutex);
        ready.swap(m_encodedQualitySamples);
    }
    while (!ready.isEmpty()) writeEncodedQualitySample(ready.dequeue());
}

void StatsCollector::writeEncodedQualitySample(EncodedQualitySample sample)
{
    if (!sample.sink || !sample.sink->imageFile.isOpen() || sample.png.isEmpty()) return;
    QualityVideoSink& sink = *sample.sink;
    const qint64 offset = sink.imageFile.pos();
    if (sink.imageFile.write(sample.png) != sample.png.size()) {
        qWarning() << "[StatsCollector] PNG 质量采样写入失败";
        return;
    }
    sink.indexStream << sample.captureMs << '\t' << offset << '\t'
                     << sample.png.size() << '\t' << sample.width << '\t'
                     << sample.height << '\t' << sample.arrivalMs << '\n';
}

void StatsCollector::recordReferenceCameraFrame(const QImage& frame, qint64 captureMs)
{
    recordQualityFrame(m_refCamera, frame, frame.width(), frame.height(), captureMs);
}

void StatsCollector::recordReferenceScreenFrame(const QImage& frame, qint64 captureMs)
{
    recordQualityFrame(m_refScreen, frame, frame.width(), frame.height(), captureMs);
}

#endif

// ──── 定时输出 ────

void StatsCollector::tick()
{
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    flushEncodedQualitySamples();
#endif
    double elapsed = m_clock.elapsed() / 1000.0;

    QJsonObject json;
    json["elapsed"] = elapsed;
    json["timestamp_utc"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    QJsonObject a;
    a["tx_pkts"] = m_audioSent.packets;
    a["tx_kbps"] = m_audioSent.bytes * 8.0 / 1000.0;
    a["rx_pkts"] = m_audioRecv.packets;
    a["rx_kbps"] = m_audioRecv.bytes * 8.0 / 1000.0;
    a["q"] = m_audioQueueDepth.load(std::memory_order_acquire);
    json["audio"] = a;

    QJsonObject c;
    c["tx_fps"] = m_cameraSent.packets;   // 每个编码帧一个 RTP 包（非 FU-A）
    c["tx_kbps"] = m_cameraSent.bytes * 8.0 / 1000.0;
    c["rx_fps"] = m_cameraRecv.packets;
    json["camera"] = c;

    QJsonObject s;
    s["tx_fps"] = m_screenSent.packets;
    s["tx_kbps"] = m_screenSent.bytes * 8.0 / 1000.0;
    s["rx_fps"] = m_screenRecv.packets;
    json["screen"] = s;

    m_stream << QJsonDocument(json).toJson(QJsonDocument::Compact) << "\n";
    m_stream.flush();

    // 清零计数器
    m_audioSent  = {};
    m_audioRecv  = {};
    m_cameraSent = {};
    m_cameraRecv = {};
    m_screenSent = {};
    m_screenRecv = {};
}
