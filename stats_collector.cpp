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

void StatsCollector::countReceivedAudio(const QByteArray& data, unsigned int ssrc, qint64 captureMs)
{
    m_audioRecv.packets++;
    m_audioRecv.bytes += data.size();
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    recordQualityAudioFrame(m_degAudio, data, captureMs, ssrc);
#else
    Q_UNUSED(ssrc);
    Q_UNUSED(captureMs);
#endif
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
    sink.indexStream << "capture_ms\toffset\tsize\twidth\theight\tarrival_ms\tframe_id\n";
    sink.timelineStream << "capture_ms\tarrival_ms\twidth\theight\tframe_id\n";
    sink.lastSampleBucket = -1;
    sink.nextFrameId = 0;
    return true;
}

bool StatsCollector::openQualityAudioSink(QualityAudioSink& sink, const QString& stem)
{
    const QDir dir(m_qualityArtifactDir);
    sink.pcmFile.setFileName(dir.filePath(stem + QStringLiteral(".pcm")));
    sink.indexFile.setFileName(dir.filePath(stem + QStringLiteral(".tsv")));
    if (!sink.pcmFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || !sink.indexFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        qWarning() << "[StatsCollector] 无法创建音频质量采样文件:" << stem;
        return false;
    }
    sink.indexFile.write(
        "capture_ms\toffset\tsize\tsample_rate\tchannels\tsamples"
        "\tarrival_ms\tframe_id\tssrc\n");
    sink.nextFrameId = 0;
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
    openQualityAudioSink(m_refAudio, QStringLiteral("ref_audio"));
    openQualityAudioSink(m_degAudio, QStringLiteral("deg_audio"));
    openQualityAudioSink(m_playAudio, QStringLiteral("play_audio"));
    openQualitySink(m_refCamera, QStringLiteral("ref_camera"));
    openQualitySink(m_refScreen, QStringLiteral("ref_screen"));
    openQualitySink(m_degCamera, QStringLiteral("deg_camera"));
    openQualitySink(m_degScreen, QStringLiteral("deg_screen"));
    openQualitySink(m_presentCamera, QStringLiteral("present_camera"));
    openQualitySink(m_presentScreen, QStringLiteral("present_screen"));

    m_qualityEncodeThread = new QThread();
    m_qualityEncodeWorker = new QObject();
    m_qualityEncodeWorker->moveToThread(m_qualityEncodeThread);
    connect(m_qualityEncodeThread, &QThread::finished,
            m_qualityEncodeWorker, &QObject::deleteLater);
    m_qualityEncodeThread->start();
    {
        QMutexLocker lock(&m_qualityResultMutex);
        m_qualityAudioAccepting = true;
    }
}

void StatsCollector::closeQualityArtifacts()
{
    // SDL's playback callback can submit presentation samples concurrently.
    // Close the admission gate before draining so no sample can be queued
    // between the final flush and file closure.
    {
        QMutexLocker lock(&m_qualityResultMutex);
        m_qualityAudioAccepting = false;
    }
    // FIFO barrier: when this no-op runs, every queued conversion/PNG job has
    // produced its result. Append those results before closing the files.
    if (m_qualityEncodeWorker && m_qualityEncodeThread
            && m_qualityEncodeThread->isRunning()) {
        QMetaObject::invokeMethod(m_qualityEncodeWorker, []() {},
                                  Qt::BlockingQueuedConnection);
    }
    flushEncodedQualitySamples();
    flushQualityAudioSamples();

    QualityAudioSink* audioSinks[] = {&m_refAudio, &m_degAudio, &m_playAudio};
    for (QualityAudioSink* sink : audioSinks) {
        if (sink->indexFile.isOpen()) {
            sink->indexFile.close();
        }
        if (sink->pcmFile.isOpen()) sink->pcmFile.close();
        sink->nextFrameId = 0;
    }

    if (m_qualityEncodeThread) {
        m_qualityEncodeThread->quit();
        m_qualityEncodeThread->wait(5000);
        delete m_qualityEncodeThread;
        m_qualityEncodeThread = nullptr;
        m_qualityEncodeWorker = nullptr;
    }

    QualityVideoSink* sinks[] = {&m_refCamera, &m_refScreen, &m_degCamera, &m_degScreen,
                                 &m_presentCamera, &m_presentScreen};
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
        sink->nextFrameId = 0;
    }
}

void StatsCollector::recordQualityAudioFrame(QualityAudioSink& sink,
                                             const QByteArray& pcm,
                                             qint64 captureMs,
                                             unsigned int ssrc)
{
    if (pcm.isEmpty() || captureMs < 0) return;
    QualityAudioSample sample;
    sample.sink = &sink;
    sample.pcm = pcm;
    sample.captureMs = captureMs;
    sample.arrivalMs = m_qualityClock.isValid() ? m_qualityClock.elapsed() : -1;
    sample.ssrc = ssrc;
    QMutexLocker lock(&m_qualityResultMutex);
    if (!m_qualityAudioAccepting
            || !sink.pcmFile.isOpen() || !sink.indexFile.isOpen()) return;
    // More than 80 seconds of 20 ms frames means the writer is no longer
    // keeping up. Keep the queue bounded; missing evidence will fail T4.
    if (m_qualityAudioSamples.size() >= 4096) {
        qWarning() << "[StatsCollector] PCM 质量采样队列已满";
        return;
    }
    sample.frameId = sink.nextFrameId++;
    m_qualityAudioSamples.enqueue(std::move(sample));
}

void StatsCollector::flushQualityAudioSamples()
{
    QQueue<QualityAudioSample> ready;
    {
        QMutexLocker lock(&m_qualityResultMutex);
        ready.swap(m_qualityAudioSamples);
    }

    QualityAudioSink* sinks[] = {&m_refAudio, &m_degAudio, &m_playAudio};
    for (QualityAudioSink* sink : sinks) {
        if (!sink->pcmFile.isOpen() || !sink->indexFile.isOpen()) continue;
        QByteArray pcmBatch;
        QByteArray indexBatch;
        const qint64 baseOffset = sink->pcmFile.pos();
        for (const QualityAudioSample& sample : ready) {
            if (sample.sink != sink) continue;
            const qint64 offset = baseOffset + pcmBatch.size();
            const int sampleCount = sample.pcm.size() / static_cast<int>(sizeof(qint16));
            pcmBatch.append(sample.pcm);
            indexBatch.append(QByteArray::number(sample.captureMs)).append('\t')
                .append(QByteArray::number(offset)).append('\t')
                .append(QByteArray::number(sample.pcm.size())).append("\t48000\t1\t")
                .append(QByteArray::number(sampleCount)).append('\t')
                .append(QByteArray::number(sample.arrivalMs)).append('\t')
                .append(QByteArray::number(sample.frameId)).append('\t')
                .append(QByteArray::number(sample.ssrc)).append('\n');
        }
        if (!pcmBatch.isEmpty() && sink->pcmFile.write(pcmBatch) != pcmBatch.size())
            qWarning() << "[StatsCollector] PCM 质量采样批量写入失败";
        if (!indexBatch.isEmpty() && sink->indexFile.write(indexBatch) != indexBatch.size())
            qWarning() << "[StatsCollector] PCM 质量索引批量写入失败";
    }
}

void StatsCollector::recordQualityFrame(QualityVideoSink& sink, const QImage& frame,
                                        int width, int height, qint64 captureMs)
{
    if (!sink.timelineFile.isOpen() || frame.isNull() || captureMs < 0) return;
    const qint64 arrivalMs = m_qualityClock.isValid() ? m_qualityClock.elapsed() : -1;
    const quint64 frameId = sink.nextFrameId++;
    sink.timelineStream << captureMs << '\t' << arrivalMs << '\t'
                        << width << '\t' << height << '\t' << frameId << '\n';

    const qint64 bucket = captureMs / kQualitySamplePeriodMs;
    if (bucket == sink.lastSampleBucket || !sink.imageFile.isOpen()) return;
    sink.lastSampleBucket = bucket;

    enqueueQualitySample(sink, frame, width, height, captureMs, arrivalMs, frameId);
}

void StatsCollector::recordDecodedQualityFrame(QualityVideoSink& sink, const YuvFrame& frame,
                                               int width, int height, qint64 captureMs)
{
    if (!sink.timelineFile.isOpen() || captureMs < 0) return;
    const qint64 arrivalMs = m_qualityClock.isValid() ? m_qualityClock.elapsed() : -1;
    const quint64 frameId = sink.nextFrameId++;
    sink.timelineStream << captureMs << '\t' << arrivalMs << '\t'
                        << width << '\t' << height << '\t' << frameId << '\n';

    const qint64 bucket = captureMs / kQualitySamplePeriodMs;
    if (bucket == sink.lastSampleBucket || !sink.imageFile.isOpen()) return;
    sink.lastSampleBucket = bucket;
    enqueueDecodedQualitySample(sink, frame, width, height, captureMs, arrivalMs, frameId);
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
                                          qint64 arrivalMs, quint64 frameId)
{
    if (!m_qualityEncodeWorker || frame.isNull()) return;
    QualityVideoSink* sinkPtr = &sink;
    QMetaObject::invokeMethod(m_qualityEncodeWorker,
        [this, sinkPtr, frame, width, height, captureMs, arrivalMs, frameId]() {
            EncodedQualitySample sample;
            sample.sink = sinkPtr;
            sample.width = width;
            sample.height = height;
            sample.captureMs = captureMs;
            sample.arrivalMs = arrivalMs;
            sample.frameId = frameId;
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
                                                 qint64 captureMs, qint64 arrivalMs,
                                                 quint64 frameId)
{
    if (!m_qualityEncodeWorker) return;
    QualityVideoSink* sinkPtr = &sink;
    QMetaObject::invokeMethod(m_qualityEncodeWorker,
        [this, sinkPtr, frame, width, height, captureMs, arrivalMs, frameId]() {
            EncodedQualitySample sample;
            sample.sink = sinkPtr;
            sample.width = width;
            sample.height = height;
            sample.captureMs = captureMs;
            sample.arrivalMs = arrivalMs;
            sample.frameId = frameId;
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
                     << sample.height << '\t' << sample.arrivalMs << '\t'
                     << sample.frameId << '\n';
}

void StatsCollector::recordReferenceAudioFrame(const QByteArray& pcm, qint64 captureMs)
{
    recordQualityAudioFrame(m_refAudio, pcm, captureMs, 0);
}

void StatsCollector::recordPresentedAudioFrame(const QByteArray& pcm, qint64 captureMs,
                                               unsigned int ssrc)
{
    recordQualityAudioFrame(m_playAudio, pcm, captureMs, ssrc);
}

void StatsCollector::recordReferenceCameraFrame(const QImage& frame, qint64 captureMs)
{
    recordQualityFrame(m_refCamera, frame, frame.width(), frame.height(), captureMs);
}

void StatsCollector::recordReferenceScreenFrame(const QImage& frame, qint64 captureMs)
{
    recordQualityFrame(m_refScreen, frame, frame.width(), frame.height(), captureMs);
}

void StatsCollector::recordPresentedCameraFrame(const YuvFrame& frame, int width, int height,
                                                qint64 captureMs)
{
    recordDecodedQualityFrame(m_presentCamera, frame, width, height, captureMs);
}

void StatsCollector::recordPresentedScreenFrame(const YuvFrame& frame, int width, int height,
                                                qint64 captureMs)
{
    recordDecodedQualityFrame(m_presentScreen, frame, width, height, captureMs);
}

#endif

// ──── 定时输出 ────

void StatsCollector::tick()
{
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    flushEncodedQualitySamples();
    flushQualityAudioSamples();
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
