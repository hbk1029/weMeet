#include "rtc_qos_collector.h"

#include "network/rtcp/rtcp_manager.h"
#include "rtc_test_context.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMutexLocker>

#include <algorithm>

namespace {
QJsonValue nullableNumber(double value)
{
    return value >= 0.0 ? QJsonValue(value) : QJsonValue(QJsonValue::Null);
}

QString missingStatus(double value)
{
    return value >= 0.0 ? QStringLiteral("observed") : QStringLiteral("missing");
}

QString logicalVideoType(const QString& streamType)
{
    if (streamType.startsWith(QStringLiteral("camera_")))
        return QStringLiteral("camera");
    if (streamType.startsWith(QStringLiteral("screen_")))
        return QStringLiteral("screen");
    return QString();
}
}

RtcQosCollector* RtcQosCollector::instance()
{
    static RtcQosCollector collector;
    return &collector;
}

RtcQosCollector::RtcQosCollector()
{
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(100);
    connect(&m_timer, &QTimer::timeout, this, &RtcQosCollector::tick);
}

quint64 RtcQosCollector::keyFor(quint32 ssrc, const QString& direction)
{
    return (static_cast<quint64>(direction == QStringLiteral("send") ? 1 : 2) << 32)
            | ssrc;
}

qint64 RtcQosCollector::nowUs() const
{
    return m_clock.isValid() ? m_clock.nsecsElapsed() / 1000 : 0;
}

void RtcQosCollector::setRtcpManager(RtcpManager* manager)
{
    QMutexLocker locker(&m_mutex);
    m_rtcpManager = manager;
}

bool RtcQosCollector::start(QString* error)
{
    stop();
    if (m_outputPath.isEmpty()) {
        if (error) *error = QStringLiteral("QoS output path is empty");
        return false;
    }
    m_file.setFileName(m_outputPath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        if (error) *error = m_file.errorString();
        return false;
    }
    m_stream.setDevice(&m_file);
    {
        QMutexLocker locker(&m_mutex);
        m_streams.clear();
        m_running.store(true, std::memory_order_release);
        m_rtcpManager = nullptr;
    }
    m_clock.start();
    m_lastSnapshotUs = 0;
    m_timer.start();
    return true;
}

void RtcQosCollector::stop()
{
    const bool wasRunning = m_running.exchange(false, std::memory_order_acq_rel);
    if (!wasRunning && !m_file.isOpen()) return;
    m_timer.stop();

    struct StallEnd { quint32 ssrc; QString streamType; QString stage; double durationMs; };
    QList<StallEnd> endings;
    const qint64 timestampUs = nowUs();
    {
        QMutexLocker locker(&m_mutex);
        for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
            StreamState& state = it.value();
            if (state.decodeStalled) {
                endings.push_back({state.ssrc, state.streamType, QStringLiteral("decode"),
                    std::max(0.0, (timestampUs - state.decodeStallBeganUs) / 1000.0)});
                state.decodeStalled = false;
            }
            if (state.renderStalled) {
                endings.push_back({state.ssrc, state.streamType, QStringLiteral("render"),
                    std::max(0.0, (timestampUs - state.renderStallBeganUs) / 1000.0)});
                state.renderStalled = false;
            }
        }
    }
    for (const StallEnd& ending : endings) {
        emit sigStallEvent(ending.ssrc, ending.streamType, ending.stage,
                           QStringLiteral("stall_end"), ending.durationMs, true);
    }
    writeSnapshots(true);
    if (m_file.isOpen()) {
        m_stream.flush();
        m_file.close();
    }
    QMutexLocker locker(&m_mutex);
    m_rtcpManager = nullptr;
}

RtcQosCollector::StreamState& RtcQosCollector::ensureStreamLocked(
        quint32 ssrc, const QString& direction)
{
    const quint64 key = keyFor(ssrc, direction);
    StreamState& state = m_streams[key];
    state.ssrc = ssrc;
    state.direction = direction;
    if (state.streamType.isEmpty()) state.streamType = QStringLiteral("unknown");
    return state;
}

void RtcQosCollector::registerStream(quint32 ssrc, const QString& streamType,
                                     const QString& direction, int remoteUserId)
{
    if (ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    StreamState& state = ensureStreamLocked(ssrc, direction);
    state.streamType = streamType;
    state.remoteUserId = remoteUserId;
    state.active = true;
}

void RtcQosCollector::deactivateStream(quint32 ssrc, const QString& direction)
{
    QMutexLocker locker(&m_mutex);
    auto it = m_streams.find(keyFor(ssrc, direction));
    if (it != m_streams.end()) it->active = false;
}

void RtcQosCollector::recordRtpSent(quint32 ssrc, int bytes)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || bytes <= 0) return;
    QMutexLocker locker(&m_mutex);
    StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("send"));
    ++state.packets;
    state.bytes += static_cast<quint64>(bytes);
}

void RtcQosCollector::recordRtpReceived(quint32 ssrc, quint16 sequence, int bytes)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || bytes <= 0) return;
    struct CancelledStall { quint32 ssrc; QString streamType; QString stage; };
    QList<CancelledStall> cancelled;
    const qint64 timestampUs = nowUs();
    {
        QMutexLocker locker(&m_mutex);
        StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("receive"));
        const QString logicalType = logicalVideoType(state.streamType);
        if (!logicalType.isEmpty()) {
            // Simulcast low/high SSRCs are alternatives for one logical video
            // source. Receiving one layer makes the sibling inactive; its
            // silence is a layer switch, not a user-visible playback stall.
            for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
                StreamState& sibling = it.value();
                if (sibling.ssrc == ssrc
                        || sibling.direction != QStringLiteral("receive")
                        || sibling.remoteUserId != state.remoteUserId
                        || logicalVideoType(sibling.streamType) != logicalType)
                    continue;
                if (sibling.decodeStalled)
                    cancelled.push_back({sibling.ssrc, sibling.streamType,
                                         QStringLiteral("decode")});
                if (sibling.renderStalled)
                    cancelled.push_back({sibling.ssrc, sibling.streamType,
                                         QStringLiteral("render")});
                sibling.active = false;
                sibling.decodeStalled = false;
                sibling.renderStalled = false;
                sibling.decodeStallBeganUs = -1;
                sibling.renderStallBeganUs = -1;
            }
            state.active = true;
        }

        const bool resumedAfterLayerPause = state.hasSequence
                && state.lastRtpReceivedUs >= 0
                && timestampUs - state.lastRtpReceivedUs >= 1000000;
        if (resumedAfterLayerPause) {
            // The SFU deliberately does not forward an unselected simulcast
            // layer. Rebase on resume so those sender-side sequence advances
            // are not reported as network loss.
            state.hasSequence = false;
            state.baseExtendedSequence = 0;
            state.maxExtendedSequence = 0;
            state.uniquePackets = 0;
            state.previousExpected = 0;
            state.previousUnique = 0;
            state.recentSequences.clear();
        }
        state.lastRtpReceivedUs = timestampUs;
        ++state.packets;
        state.bytes += static_cast<quint64>(bytes);

        quint32 extended = sequence;
        if (!state.hasSequence) {
            state.hasSequence = true;
            state.baseExtendedSequence = extended;
            state.maxExtendedSequence = extended;
        } else {
            const quint32 cycle = state.maxExtendedSequence & 0xffff0000U;
            const quint16 maxSeq = static_cast<quint16>(state.maxExtendedSequence & 0xffffU);
            extended = cycle | sequence;
            if (sequence < maxSeq && static_cast<quint16>(maxSeq - sequence) > 32768U) {
                extended += 65536U;
            } else if (sequence > maxSeq
                       && static_cast<quint16>(sequence - maxSeq) > 32768U
                       && cycle >= 65536U) {
                extended -= 65536U;
            }
        }

        if (state.recentSequences.contains(extended)) {
            ++state.duplicatePackets;
        } else {
            state.recentSequences.insert(extended);
            ++state.uniquePackets;
            if (extended < state.maxExtendedSequence) {
                ++state.outOfOrderPackets;
            } else {
                state.maxExtendedSequence = extended;
            }
            const quint32 keepAfter = state.maxExtendedSequence > 2048U
                    ? state.maxExtendedSequence - 2048U : 0U;
            for (auto it = state.recentSequences.begin();
                 it != state.recentSequences.end();) {
                if (*it < keepAfter) it = state.recentSequences.erase(it);
                else ++it;
            }
        }
    }
    for (const CancelledStall& stall : cancelled) {
        emit sigStallEvent(stall.ssrc, stall.streamType, stall.stage,
                           QStringLiteral("stall_cancelled"), 0.0, false);
    }
}

void RtcQosCollector::recordFrameEncoded(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    ++ensureStreamLocked(ssrc, QStringLiteral("send")).encodedFrames;
}

void RtcQosCollector::recordFirstStage(quint32 ssrc, const QString& stage)
{
    bool first = false;
    {
        QMutexLocker locker(&m_mutex);
        StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("receive"));
        bool* marker = nullptr;
        if (stage == QStringLiteral("first_frame_assembled")) marker = &state.firstAssembled;
        else if (stage == QStringLiteral("first_frame_decoded")) marker = &state.firstDecoded;
        else if (stage == QStringLiteral("first_frame_rendered")) marker = &state.firstRendered;
        if (marker && !*marker) {
            *marker = true;
            first = true;
        }
    }
    if (first) emit sigFirstFrameStage(ssrc, stage);
}

void RtcQosCollector::recordFrameAssembled(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    {
        QMutexLocker locker(&m_mutex);
        ++ensureStreamLocked(ssrc, QStringLiteral("receive")).assembledFrames;
    }
    recordFirstStage(ssrc, QStringLiteral("first_frame_assembled"));
}

void RtcQosCollector::recordFrameDecoded(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    bool endedStall = false;
    double durationMs = 0.0;
    QString streamType;
    const qint64 timestampUs = nowUs();
    {
        QMutexLocker locker(&m_mutex);
        StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("receive"));
        ++state.decodedFrames;
        state.lastDecodedUs = timestampUs;
        streamType = state.streamType;
        if (state.decodeStalled) {
            endedStall = true;
            durationMs = std::max(0.0,
                (timestampUs - state.decodeStallBeganUs) / 1000.0);
            state.decodeStalled = false;
            state.decodeStallBeganUs = -1;
        }
    }
    recordFirstStage(ssrc, QStringLiteral("first_frame_decoded"));
    if (endedStall) {
        emit sigStallEvent(ssrc, streamType, QStringLiteral("decode"),
                           QStringLiteral("stall_end"), durationMs, false);
    }
}

void RtcQosCollector::recordFrameRendered(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    bool endedStall = false;
    double durationMs = 0.0;
    QString streamType;
    const qint64 timestampUs = nowUs();
    {
        QMutexLocker locker(&m_mutex);
        StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("receive"));
        ++state.renderedFrames;
        state.lastRenderedUs = timestampUs;
        streamType = state.streamType;
        if (state.renderStalled) {
            endedStall = true;
            durationMs = std::max(0.0,
                (timestampUs - state.renderStallBeganUs) / 1000.0);
            state.renderStalled = false;
            state.renderStallBeganUs = -1;
        }
    }
    recordFirstStage(ssrc, QStringLiteral("first_frame_rendered"));
    if (endedStall) {
        emit sigStallEvent(ssrc, streamType, QStringLiteral("render"),
                           QStringLiteral("stall_end"),
                           durationMs, false);
    }
}

void RtcQosCollector::recordNackSent(quint32 ssrc, int requestedPackets)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || requestedPackets <= 0) return;
    QMutexLocker locker(&m_mutex);
    StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("receive"));
    ++state.nackSent;
    state.nackRequestedPackets += static_cast<quint64>(requestedPackets);
}

void RtcQosCollector::recordNackReceived(quint32 ssrc, int requestedPackets)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || requestedPackets <= 0) return;
    QMutexLocker locker(&m_mutex);
    StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("send"));
    ++state.nackReceived;
    state.nackRequestedPackets += static_cast<quint64>(requestedPackets);
}

void RtcQosCollector::recordQueueDrop(quint32 ssrc, int packets)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || packets <= 0) return;
    QMutexLocker locker(&m_mutex);
    ensureStreamLocked(ssrc, QStringLiteral("send")).droppedByQueue += packets;
}

void RtcQosCollector::recordAudioFifoDrop(quint32 ssrc, int frames)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || frames <= 0) return;
    QMutexLocker locker(&m_mutex);
    ensureStreamLocked(ssrc, QStringLiteral("receive")).droppedByAudioFifo += frames;
}

void RtcQosCollector::recordDecoderDrop(quint32 ssrc, int frames)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0 || frames <= 0) return;
    QMutexLocker locker(&m_mutex);
    ensureStreamLocked(ssrc, QStringLiteral("receive")).droppedByDecoder += frames;
}

void RtcQosCollector::recordRetransmit(quint32 ssrc, bool hit)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    StreamState& state = ensureStreamLocked(ssrc, QStringLiteral("send"));
    if (hit) ++state.retransmitPackets;
    else ++state.retransmitMissPackets;
}

void RtcQosCollector::recordIdrRequestSent(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    ++ensureStreamLocked(ssrc, QStringLiteral("receive")).idrRequestSent;
}

void RtcQosCollector::recordIdrRequestReceived(quint32 ssrc)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    ++ensureStreamLocked(ssrc, QStringLiteral("send")).idrRequestReceived;
}

void RtcQosCollector::setAudioFifoMs(quint32 ssrc, int milliseconds)
{
    if (!m_running.load(std::memory_order_acquire) || ssrc == 0) return;
    QMutexLocker locker(&m_mutex);
    ensureStreamLocked(ssrc, QStringLiteral("receive")).audioFifoMs = milliseconds;
}

void RtcQosCollector::resetWindow(StreamState& state)
{
    state.packets = 0;
    state.bytes = 0;
    state.duplicatePackets = 0;
    state.outOfOrderPackets = 0;
    state.nackSent = 0;
    state.nackReceived = 0;
    state.nackRequestedPackets = 0;
    state.retransmitPackets = 0;
    state.retransmitMissPackets = 0;
    state.idrRequestSent = 0;
    state.idrRequestReceived = 0;
    state.encodedFrames = 0;
    state.assembledFrames = 0;
    state.decodedFrames = 0;
    state.renderedFrames = 0;
    state.droppedByQueue = 0;
    state.droppedByAudioFifo = 0;
    state.droppedByDecoder = 0;
}

void RtcQosCollector::writeSnapshots(bool force)
{
    const qint64 timestampUs = nowUs();
    const qint64 deltaUs = timestampUs - m_lastSnapshotUs;
    if (!force && deltaUs < 1000000) return;
    if (deltaUs <= 0 || !m_file.isOpen()) return;
    const double deltaSeconds = deltaUs / 1000000.0;

    QList<SnapshotRow> rows;
    RtcpManager* manager = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        manager = m_rtcpManager;
        for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
            StreamState& state = it.value();
            SnapshotRow row;
            row.state = state;
            row.deltaSeconds = deltaSeconds;
            if (state.direction == QStringLiteral("receive") && state.hasSequence) {
                const quint64 expected = static_cast<quint64>(
                    state.maxExtendedSequence - state.baseExtendedSequence) + 1U;
                const quint64 expectedDelta = expected >= state.previousExpected
                        ? expected - state.previousExpected : 0;
                const quint64 uniqueDelta = state.uniquePackets >= state.previousUnique
                        ? state.uniquePackets - state.previousUnique : 0;
                if (expectedDelta > 0) {
                    const quint64 lost = expectedDelta > uniqueDelta
                            ? expectedDelta - uniqueDelta : 0;
                    row.lossRate = static_cast<double>(lost) / expectedDelta;
                }
                state.previousExpected = expected;
                state.previousUnique = state.uniquePackets;
            }
            rows.push_back(row);
            resetWindow(state);
        }
    }
    m_lastSnapshotUs = timestampUs;

    for (const SnapshotRow& row : rows) {
        const StreamState& state = row.state;
        const bool sending = state.direction == QStringLiteral("send");
        const RtcpManager::QosSnapshot rtcp = manager
                ? manager->qosSnapshot(state.ssrc, sending)
                : RtcpManager::QosSnapshot();
        QJsonObject object = RtcTestContext::instance()->commonFields();
        object.insert(QStringLiteral("event"), QStringLiteral("qos_snapshot"));
        object.insert(QStringLiteral("event_name"), QStringLiteral("qos_snapshot"));
        object.insert(QStringLiteral("operation_id"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("ssrc"), static_cast<double>(state.ssrc));
        object.insert(QStringLiteral("stream_type"), state.streamType);
        object.insert(QStringLiteral("direction"), state.direction);
        object.insert(QStringLiteral("remote_user_id"), state.remoteUserId > 0
                      ? QJsonValue(state.remoteUserId)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("result"), QStringLiteral("observed"));
        object.insert(QStringLiteral("error_code"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("timestamp_utc"),
                      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        object.insert(QStringLiteral("delta_seconds"), row.deltaSeconds);
        object.insert(QStringLiteral("send_bitrate_bps"), sending
                      ? QJsonValue(state.bytes * 8.0 / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("recv_bitrate_bps"), !sending
                      ? QJsonValue(state.bytes * 8.0 / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("packets_sent"), sending
                      ? QJsonValue(static_cast<double>(state.packets))
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("packets_received"), !sending
                      ? QJsonValue(static_cast<double>(state.packets))
                      : QJsonValue(QJsonValue::Null));
        const double networkLoss = sending && rtcp.lossRate >= 0.0
                ? rtcp.lossRate : row.lossRate;
        object.insert(QStringLiteral("network_packet_loss_rate"), nullableNumber(networkLoss));
        object.insert(QStringLiteral("network_packet_loss_status"), missingStatus(networkLoss));
        object.insert(QStringLiteral("post_recovery_loss_rate"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("post_recovery_loss_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("rtt_ms"), nullableNumber(rtcp.rttMs));
        object.insert(QStringLiteral("rtt_status"), missingStatus(rtcp.rttMs));
        object.insert(QStringLiteral("jitter_ms"), nullableNumber(rtcp.jitterMs));
        object.insert(QStringLiteral("jitter_status"), missingStatus(rtcp.jitterMs));
        object.insert(QStringLiteral("duplicate_packets"), !sending
                      ? QJsonValue(static_cast<double>(state.duplicatePackets))
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("out_of_order_packets"), !sending
                      ? QJsonValue(static_cast<double>(state.outOfOrderPackets))
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("nack_sent"), static_cast<double>(state.nackSent));
        object.insert(QStringLiteral("nack_received"), static_cast<double>(state.nackReceived));
        object.insert(QStringLiteral("nack_requested_packets"),
                      static_cast<double>(state.nackRequestedPackets));
        object.insert(QStringLiteral("retransmit_packets"),
                      static_cast<double>(state.retransmitPackets));
        object.insert(QStringLiteral("retransmit_miss_packets"),
                      static_cast<double>(state.retransmitMissPackets));
        object.insert(QStringLiteral("idr_request_sent"),
                      static_cast<double>(state.idrRequestSent));
        object.insert(QStringLiteral("idr_request_received"),
                      static_cast<double>(state.idrRequestReceived));
        object.insert(QStringLiteral("pli_sent"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("pli_received"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("pli_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("keyframe_count"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("keyframe_count_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("encode_fps"), sending
                      ? QJsonValue(state.encodedFrames / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("assembled_fps"), !sending
                      ? QJsonValue(state.assembledFrames / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("decode_fps"), !sending
                      ? QJsonValue(state.decodedFrames / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("render_fps"), !sending
                      ? QJsonValue(state.renderedFrames / row.deltaSeconds)
                      : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("encode_time_ms"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("encode_time_max_ms"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("encode_time_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("decode_time_ms"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("decode_time_max_ms"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("decode_time_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("audio_fifo_ms"), state.audioFifoMs >= 0
                      ? QJsonValue(state.audioFifoMs) : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("jitter_buffer_ms"), state.audioFifoMs >= 0
                      ? QJsonValue(state.audioFifoMs) : QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("jitter_buffer_status"), state.audioFifoMs >= 0
                      ? QStringLiteral("audio_fifo_proxy") : QStringLiteral("missing"));
        object.insert(QStringLiteral("pacer_queue_ms"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("pacer_queue_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("downlink_queue_packets"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("downlink_queue_bytes"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("downlink_queue_status"), QStringLiteral("missing"));
        object.insert(QStringLiteral("dropped_by_queue"),
                      static_cast<double>(state.droppedByQueue));
        object.insert(QStringLiteral("dropped_by_audio_fifo"),
                      static_cast<double>(state.droppedByAudioFifo));
        object.insert(QStringLiteral("dropped_by_jitter_buffer"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("dropped_by_jitter_buffer_status"),
                      QStringLiteral("missing"));
        object.insert(QStringLiteral("dropped_by_decoder"),
                      static_cast<double>(state.droppedByDecoder));
        object.insert(QStringLiteral("dropped_by_renderer"), QJsonValue(QJsonValue::Null));
        object.insert(QStringLiteral("dropped_by_renderer_status"), QStringLiteral("missing"));
        m_stream << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
    }
    m_stream.flush();
}

void RtcQosCollector::tick()
{
    if (!m_running.load(std::memory_order_acquire)) return;
    const qint64 timestampUs = nowUs();
    struct StallBegin { quint32 ssrc; QString streamType; QString stage; };
    QList<StallBegin> beginnings;
    {
        QMutexLocker locker(&m_mutex);
        for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
            StreamState& state = it.value();
            if (!state.active || state.direction != QStringLiteral("receive")) continue;
            if (state.streamType != QStringLiteral("audio")
                    && state.firstDecoded && !state.decodeStalled
                    && state.lastDecodedUs >= 0
                    && timestampUs - state.lastDecodedUs >= 500000) {
                state.decodeStalled = true;
                state.decodeStallBeganUs = state.lastDecodedUs + 500000;
                beginnings.push_back({state.ssrc, state.streamType,
                                      QStringLiteral("decode")});
            }
            const qint64 thresholdUs = state.streamType == QStringLiteral("audio")
                    ? 80000 : 500000;
            if (state.firstRendered && !state.renderStalled && state.lastRenderedUs >= 0
                    && timestampUs - state.lastRenderedUs >= thresholdUs) {
                state.renderStalled = true;
                state.renderStallBeganUs = state.lastRenderedUs + thresholdUs;
                beginnings.push_back({state.ssrc, state.streamType,
                                      QStringLiteral("render")});
            }
        }
    }
    for (const StallBegin& beginning : beginnings) {
        emit sigStallEvent(beginning.ssrc, beginning.streamType, beginning.stage,
                           QStringLiteral("stall_begin"), 0.0, false);
    }
    writeSnapshots(false);
}
