#pragma once

#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTextStream>
#include <QTimer>

#include <atomic>

class RtcpManager;

// Test-only per-SSRC telemetry. Media threads only update bounded in-memory
// counters; JSONL serialization stays on the collector's QObject thread.
class RtcQosCollector : public QObject
{
    Q_OBJECT
public:
    static RtcQosCollector* instance();

    void setOutputPath(const QString& path) { m_outputPath = path; }
    void setRtcpManager(RtcpManager* manager);
    bool start(QString* error = nullptr);
    void stop();

    void registerStream(quint32 ssrc, const QString& streamType,
                        const QString& direction, int remoteUserId = 0);
    void deactivateStream(quint32 ssrc, const QString& direction);
    void recordRtpSent(quint32 ssrc, int bytes);
    void recordRtpReceived(quint32 ssrc, quint16 sequence, int bytes);
    void recordFrameEncoded(quint32 ssrc);
    void recordFrameAssembled(quint32 ssrc);
    void recordFrameDecoded(quint32 ssrc);
    void recordFrameRendered(quint32 ssrc);
    void recordNackSent(quint32 ssrc, int requestedPackets);
    void recordNackReceived(quint32 ssrc, int requestedPackets);
    void recordRetransmit(quint32 ssrc, bool hit);
    void recordIdrRequestSent(quint32 ssrc);
    void recordIdrRequestReceived(quint32 ssrc);
    void recordQueueDrop(quint32 ssrc, int packets = 1);
    void recordAudioFifoDrop(quint32 ssrc, int frames = 1);
    void setAudioFifoMs(quint32 ssrc, int milliseconds);
    void recordDecoderDrop(quint32 ssrc, int frames = 1);

signals:
    void sigFirstFrameStage(quint32 ssrc, QString stage);
    void sigStallEvent(quint32 ssrc, QString streamType, QString stage,
                       QString eventName, double durationMs,
                       bool endedBySession);

private slots:
    void tick();

private:
    struct StreamState {
        quint32 ssrc = 0;
        QString streamType;
        QString direction;
        int remoteUserId = 0;
        bool active = true;

        quint64 packets = 0;
        quint64 bytes = 0;
        quint64 duplicatePackets = 0;
        quint64 outOfOrderPackets = 0;
        quint64 nackSent = 0;
        quint64 nackReceived = 0;
        quint64 nackRequestedPackets = 0;
        quint64 retransmitPackets = 0;
        quint64 retransmitMissPackets = 0;
        quint64 idrRequestSent = 0;
        quint64 idrRequestReceived = 0;
        quint64 encodedFrames = 0;
        quint64 assembledFrames = 0;
        quint64 decodedFrames = 0;
        quint64 renderedFrames = 0;
        quint64 droppedByQueue = 0;
        quint64 droppedByAudioFifo = 0;
        quint64 droppedByDecoder = 0;
        int audioFifoMs = -1;

        bool hasSequence = false;
        quint32 baseExtendedSequence = 0;
        quint32 maxExtendedSequence = 0;
        quint64 uniquePackets = 0;
        quint64 previousExpected = 0;
        quint64 previousUnique = 0;
        QSet<quint32> recentSequences;
        qint64 lastRtpReceivedUs = -1;

        bool firstAssembled = false;
        bool firstDecoded = false;
        bool firstRendered = false;
        qint64 lastDecodedUs = -1;
        qint64 lastRenderedUs = -1;
        bool decodeStalled = false;
        qint64 decodeStallBeganUs = -1;
        bool renderStalled = false;
        qint64 renderStallBeganUs = -1;
    };

    struct SnapshotRow {
        StreamState state;
        double deltaSeconds = 0.0;
        double lossRate = -1.0;
    };

    RtcQosCollector();
    static quint64 keyFor(quint32 ssrc, const QString& direction);
    StreamState& ensureStreamLocked(quint32 ssrc, const QString& direction);
    void recordFirstStage(quint32 ssrc, const QString& stage);
    void writeSnapshots(bool force);
    void resetWindow(StreamState& state);
    qint64 nowUs() const;

    mutable QMutex m_mutex;
    QHash<quint64, StreamState> m_streams;
    QElapsedTimer m_clock;
    QTimer m_timer;
    QFile m_file;
    QTextStream m_stream;
    QString m_outputPath;
    RtcpManager* m_rtcpManager = nullptr;
    qint64 m_lastSnapshotUs = 0;
    std::atomic<bool> m_running{false};
};
