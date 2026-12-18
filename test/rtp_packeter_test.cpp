#include "../network/rtp/rtp_packeter.h"
#include "../network/rtcp/rtcp_manager.h"
#include "../sync/av_sync.h"

#include <cassert>
#include <QtEndian>

static QByteArray makeReceiverReport(unsigned int reporterSsrc,
                                     unsigned int reporteeSsrc,
                                     unsigned char fractionLost,
                                     unsigned int jitter)
{
    QByteArray packet(RtcpManager::RR_BYTES, 0);
    auto* data = reinterpret_cast<unsigned char*>(packet.data());
    data[0] = 0x81;
    data[1] = RtcpManager::PT_RR;
    qToBigEndian<quint16>(7, data + 2);
    qToBigEndian<quint32>(reporterSsrc, data + 4);
    qToBigEndian<quint32>(reporteeSsrc, data + 8);
    data[12] = fractionLost;
    qToBigEndian<quint32>(jitter, data + 20);
    return packet;
}

static QByteArray makeSenderReport(unsigned int ssrc,
                                   unsigned int ntpHigh = 0,
                                   unsigned int ntpLow = 0,
                                   unsigned int rtpTimestamp = 0)
{
    QByteArray packet(RtcpManager::SR_BYTES, 0);
    auto* data = reinterpret_cast<unsigned char*>(packet.data());
    data[0] = 0x80;
    data[1] = RtcpManager::PT_SR;
    qToBigEndian<quint16>(6, data + 2);
    qToBigEndian<quint32>(ssrc, data + 4);
    qToBigEndian<quint32>(ntpHigh, data + 8);
    qToBigEndian<quint32>(ntpLow, data + 12);
    qToBigEndian<quint32>(rtpTimestamp, data + 16);
    return packet;
}

int main()
{
    const unsigned char sr[] = {0x80, 200, 0x00, 0x06};
    const unsigned char rr[] = {0x81, 201, 0x00, 0x07};
    const unsigned char sdes[] = {0x80, 202, 0x00, 0x01};
    const unsigned char bye[] = {0x80, 203, 0x00, 0x01};
    const unsigned char app[] = {0x80, 204, 0x00, 0x02};
    const unsigned char belowRtcp[] = {0x80, 199, 0x00, 0x01};
    const unsigned char aboveRtcp[] = {0x80, 205, 0x00, 0x01};
    const unsigned char rtp[] = {0x80, PT_OPUS, 0x00, 0x01};
    const unsigned char wrongVersion[] = {0x40, 200, 0x00, 0x06};

    assert(RtpPacketer::isRtcp(sr, sizeof(sr)));
    assert(RtpPacketer::isRtcp(rr, sizeof(rr)));
    assert(RtpPacketer::isRtcp(sdes, sizeof(sdes)));
    assert(RtpPacketer::isRtcp(bye, sizeof(bye)));
    assert(RtpPacketer::isRtcp(app, sizeof(app)));
    assert(!RtpPacketer::isRtcp(belowRtcp, sizeof(belowRtcp)));
    assert(!RtpPacketer::isRtcp(aboveRtcp, sizeof(aboveRtcp)));
    assert(!RtpPacketer::isRtcp(rtp, sizeof(rtp)));
    assert(!RtpPacketer::isRtcp(wrongVersion, sizeof(wrongVersion)));
    assert(!RtpPacketer::isRtcp(sr, 1));
    assert(!RtpPacketer::isRtcp(nullptr, 0));

    // RTP marker is the high bit of byte 1, not the padding bit of byte 0.
    unsigned short sequence = 10;
    QByteArray smallPayload(20, 'x');
    smallPayload[0] = static_cast<char>(0x65);
    const auto singlePackets = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(smallPayload.constData()),
        smallPayload.size(), PT_H264, sequence, 1234, 99, 100);
    assert(singlePackets.size() == 1);
    assert((static_cast<unsigned char>(singlePackets[0][0]) & 0x01) == 0);
    assert((static_cast<unsigned char>(singlePackets[0][1]) & 0x80) != 0);
    assert(RtpPacketer::readHeader(
        reinterpret_cast<const unsigned char*>(singlePackets[0].constData()),
        singlePackets[0].size()).marker);

    // Do not emit a corrupted H.264 access unit when the middle fragment is
    // delayed. The late fragment completes the frame in sequence order.
    sequence = 100;
    QByteArray fragmentedPayload(201, 'z');
    fragmentedPayload[0] = static_cast<char>(0x65);
    const auto fragmented = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(fragmentedPayload.constData()),
        fragmentedPayload.size(), PT_H264, sequence, 5678, 1000, 100);
    assert(fragmented.size() == 3);
    std::map<unsigned int, FuABuffer> assembly;
    auto first = RtpPacketer::unpack(
        reinterpret_cast<const unsigned char*>(fragmented[0].constData()),
        fragmented[0].size(), assembly);
    auto last = RtpPacketer::unpack(
        reinterpret_cast<const unsigned char*>(fragmented[2].constData()),
        fragmented[2].size(), assembly);
    assert(first.payload.isEmpty());
    assert(last.payload.isEmpty());
    auto completed = RtpPacketer::unpack(
        reinterpret_cast<const unsigned char*>(fragmented[1].constData()),
        fragmented[1].size(), assembly);
    assert(completed.payload == fragmentedPayload);

    // DLSR must use the same monotonic clock as its receive timestamp. A
    // foreign elapsed value used to underflow to a multi-second bogus RTT.
    RtcpManager receiver;
    receiver.recordReceived(777, 10, 100, 9000, 100, PT_H264);
    const QByteArray senderReport = makeSenderReport(777);
    assert(receiver.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(senderReport.constData()),
        senderReport.size(), 4295));
    QByteArray generatedRr;
    receiver.sendAllReceiverReports(900, [&generatedRr](const unsigned char* bytes, int size) {
        generatedRr = QByteArray(reinterpret_cast<const char*>(bytes), size);
    });
    assert(generatedRr.size() == RtcpManager::RR_BYTES);
    assert(qFromBigEndian<quint32>(
        reinterpret_cast<const unsigned char*>(generatedRr.constData()) + 28) < 65536U);

    // Audio uses bitrate=0 so it can emit sender reports without ever producing
    // a video-encoder bitrate decision.
    RtcpManager manager;
    manager.addLocalStream(100, RtcpManager::STREAM_CAMERA, 0);
    QByteArray audioRr = makeReceiverReport(900, 100, 64, 480);
    assert(manager.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(audioRr.constData()), audioRr.size(), 1));
    assert(manager.tuneBitrate().bitrate == 0);
    const auto audioQos = manager.qosSnapshot(100, true);
    assert(audioQos.lossRate == 0.25);
    assert(audioQos.jitterMs == 10.0);
    assert(audioQos.rttMs < 0.0);

    // A single RR sample may produce at most one AIMD decision. A second
    // decision must wait for the next RR instead of repeatedly hitting min/max
    // inside one timer tick.
    manager.addLocalStream(101, RtcpManager::STREAM_CAMERA, 3000000);
    QByteArray videoRr = makeReceiverReport(900, 101, 64, 900);
    assert(manager.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(videoRr.constData()), videoRr.size(), 2));
    auto decision = manager.tuneBitrate();
    assert(decision.ssrc == 101);
    assert(decision.bitrate == 2400000);
    assert(manager.tuneBitrate().bitrate == 0);
    assert(manager.qosSnapshot(777, false).lossRate < 0.0);
    manager.recordReceived(777, 10, 100, 9000, 100, PT_H264);
    manager.recordReceived(777, 11, 100, 12000, 133, PT_H264);
    const auto receiveQos = manager.qosSnapshot(777, false);
    assert(receiveQos.lossRate == 0.0);
    assert(receiveQos.jitterMs >= 0.0);
    assert(receiveQos.rttMs < 0.0);
    RtcpManager resumedLayer;
    resumedLayer.recordReceived(888, 10, 100, 9000, 100, PT_H264);
    resumedLayer.recordReceived(888, 1000, 100, 180000, 2100, PT_H264);
    const auto resumedQos = resumedLayer.qosSnapshot(888, false);
    assert(resumedQos.lossRate == 0.0);
    assert(resumedQos.jitterMs == 0.0);

    // Cross-media A/V sync must use the sender's common NTP timeline. The two
    // SR packets intentionally arrive 900 ms apart; network delay must not
    // become a 900 ms A/V offset.
    RtcpManager timeline;
    timeline.recordReceived(1001, 1, 100, 48000, 100, PT_OPUS);
    timeline.recordReceived(1002, 1, 100, 90000, 1000, PT_H264);
    const QByteArray audioSr = makeSenderReport(1001, 3900000000U, 0, 48000);
    const QByteArray videoSr = makeSenderReport(1002, 3900000000U, 0, 90000);
    assert(timeline.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(audioSr.constData()), audioSr.size(), 100));
    assert(timeline.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(videoSr.constData()), videoSr.size(), 1000));
    assert(timeline.senderToReceiverMs(1002, 1500)
           - timeline.senderToReceiverMs(1001, 1500) == 900);
    assert(timeline.senderToTimelineMs(1002, 1500)
           == timeline.senderToTimelineMs(1001, 1500));
    qint64 alignedAudioClock = 1500;
    AVSync timelineSyncer;
    timelineSyncer.setAudioClock([&alignedAudioClock](unsigned int) { return alignedAudioClock; });
    timelineSyncer.setRtcpManager(&timeline);
    assert(timelineSyncer.decide(1002, 1001, 1500, false) == AVSync::Render);

    // A stable out-of-window offset cannot freeze video indefinitely. After a
    // bounded correction interval the synchronizer keeps rendering until the
    // clocks return to the normal window.
    AVSync syncer;
    qint64 audioClock = 1000;
    syncer.setAudioClock([&audioClock](unsigned int) { return audioClock; });
    AVSync::Action action = AVSync::Render;
    for (qint64 videoClock = 1300; videoClock <= 1900; videoClock += 40) {
        action = syncer.decide(2002, 0, videoClock, false);
        audioClock += 40;
    }
    assert(action == AVSync::Render);
    audioClock = 2000;
    assert(syncer.decide(2002, 0, 2300, false) == AVSync::Render);
    return 0;
}
