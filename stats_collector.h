#pragma once
#include <QObject>
#include <QByteArray>
#include <QString>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <QImage>
#include <QMutex>
#include <QQueue>
#include <QThread>
#include "video/opengl_render.h"  // YuvFrame

// 音视频实时统计采集：信号计数 + JSONL 输出 → Python 仪表盘
// 通过 --stats-dump 命令行开关启用，默认关闭
class StatsCollector : public QObject
{
    Q_OBJECT
public:
    static StatsCollector* instance();
    static void enable(bool on) { s_enabled = on; }
    static bool isEnabled() { return s_enabled; }

    void start(const QString& filePath);
    void stop();
#ifdef FEATURE_TEST_AUTOMATION
    void setOutputPath(const QString& filePath) { m_outputPath = filePath; }
    QString outputPath() const { return m_outputPath; }
#endif
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    void setQualityArtifactDir(const QString& dirPath) { m_qualityArtifactDir = dirPath; }
    void recordReferenceAudioFrame(const QByteArray& pcm, qint64 captureMs);
    void recordPresentedAudioFrame(const QByteArray& pcm, qint64 captureMs,
                                   unsigned int ssrc);
    void recordReferenceCameraFrame(const QImage& frame, qint64 captureMs);
    void recordReferenceScreenFrame(const QImage& frame, qint64 captureMs);
    void recordPresentedCameraFrame(const YuvFrame& frame, int width, int height,
                                    qint64 captureMs);
    void recordPresentedScreenFrame(const YuvFrame& frame, int width, int height,
                                    qint64 captureMs);
#endif

    // 音频播放队列深度
    void setAudioQueue(int depth) { m_audioQueueDepth = depth; }

public slots:
    void countSentAudio(const QByteArray& data, qint64 captureMs);
    void countReceivedAudio(const QByteArray& data, unsigned int /*ssrc*/, qint64 /*captureMs*/);
    void countSentVideo(const QByteArray& data, int videoSource);
    void countCameraFrame(YuvFrame /*frame*/, int /*w*/, int /*h*/, qint64 /*captureMs*/,
                          unsigned int /*ssrc*/);
    void countScreenFrame(YuvFrame /*frame*/, int /*w*/, int /*h*/, qint64 /*captureMs*/,
                          unsigned int /*ssrc*/);

private slots:
    void tick();  // 每秒触发：输出 JSONL → 重置计数器

private:
    StatsCollector() { m_timer.setTimerType(Qt::PreciseTimer); }

#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    struct QualityVideoSink {
        QFile imageFile;
        QFile indexFile;
        QTextStream indexStream;
        QFile timelineFile;
        QTextStream timelineStream;
        qint64 lastSampleBucket = -1;
        quint64 nextFrameId = 0;
    };

    struct QualityAudioSink {
        QFile pcmFile;
        QFile indexFile;
        quint64 nextFrameId = 0;
    };

    struct QualityAudioSample {
        QualityAudioSink* sink = nullptr;
        QByteArray pcm;
        qint64 captureMs = 0;
        qint64 arrivalMs = 0;
        quint64 frameId = 0;
        unsigned int ssrc = 0;
    };

    struct EncodedQualitySample {
        QualityVideoSink* sink = nullptr;
        QByteArray png;
        int width = 0;
        int height = 0;
        qint64 captureMs = 0;
        qint64 arrivalMs = 0;
        quint64 frameId = 0;
    };

    void openQualityArtifacts();
    void closeQualityArtifacts();
    bool openQualitySink(QualityVideoSink& sink, const QString& stem);
    bool openQualityAudioSink(QualityAudioSink& sink, const QString& stem);
    void recordQualityAudioFrame(QualityAudioSink& sink, const QByteArray& pcm,
                                 qint64 captureMs, unsigned int ssrc);
    void flushQualityAudioSamples();
    void recordQualityFrame(QualityVideoSink& sink, const QImage& frame,
                            int width, int height, qint64 captureMs);
    void recordDecodedQualityFrame(QualityVideoSink& sink, const YuvFrame& frame,
                                   int width, int height, qint64 captureMs);
    void enqueueQualitySample(QualityVideoSink& sink, const QImage& frame,
                              int width, int height, qint64 captureMs, qint64 arrivalMs,
                              quint64 frameId);
    void enqueueDecodedQualitySample(QualityVideoSink& sink, const YuvFrame& frame,
                                     int width, int height, qint64 captureMs, qint64 arrivalMs,
                                     quint64 frameId);
    void flushEncodedQualitySamples();
    void writeEncodedQualitySample(EncodedQualitySample sample);
#endif

    static bool s_enabled;

    struct Counter { int packets = 0; qint64 bytes = 0; };
    Counter m_audioSent, m_audioRecv;
    Counter m_cameraSent, m_cameraRecv;
    Counter m_screenSent, m_screenRecv;

    QTimer m_timer;
    QElapsedTimer m_clock;
    QFile m_file;
    QTextStream m_stream;
    std::atomic<int> m_audioQueueDepth{0};
#ifdef FEATURE_TEST_AUTOMATION
    QString m_outputPath;
#endif
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    QString m_qualityArtifactDir;
    QElapsedTimer m_qualityClock;
    QualityAudioSink m_refAudio;
    QualityAudioSink m_degAudio;
    QualityAudioSink m_playAudio;
    QualityVideoSink m_refCamera;
    QualityVideoSink m_refScreen;
    QualityVideoSink m_degCamera;
    QualityVideoSink m_degScreen;
    QualityVideoSink m_presentCamera;
    QualityVideoSink m_presentScreen;
    QThread* m_qualityEncodeThread = nullptr;
    QObject* m_qualityEncodeWorker = nullptr;
    QMutex m_qualityResultMutex;
    bool m_qualityAudioAccepting = false;
    QQueue<QualityAudioSample> m_qualityAudioSamples;
    QQueue<EncodedQualitySample> m_encodedQualitySamples;
#endif
};
