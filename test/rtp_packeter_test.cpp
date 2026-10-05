#include "../network/rtp_packeter.h"
#include "../network/rtcp_manager.h"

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

    // Audio uses bitrate=0 so it can emit sender reports without ever producing
    // a video-encoder bitrate decision.
    RtcpManager manager;
    manager.addLocalStream(100, RtcpManager::STREAM_CAMERA, 0);
    QByteArray audioRr = makeReceiverReport(900, 100, 64, 480);
    assert(manager.processRtcpPacket(
        reinterpret_cast<const unsigned char*>(audioRr.constData()), audioRr.size(), 1));
    assert(manager.tuneBitrate().bitrate == 0);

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
    return 0;
}
