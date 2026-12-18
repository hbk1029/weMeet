#include "network/udp_client.h"
#include "network/tcp_client.h"
#include "network/rtp/rtp_client.h"
#include "network/rtp/rtp_retrans.h"
#include "network/rtcp/rtcp_manager.h"
#include "sync/av_sync.h"
#include "audio/audio_playback.h"
#include <QCoreApplication>
#include <QThread>
#include <QTcpServer>
#include <cstring>
#include <memory>
#include <QtEndian>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (false)
// Keep tests from writing the application's global trace log.
void traceLog(const char*, int, const char*, const char*, ...) {}
void initTraceLog() {}

static bool waitFor(const std::function<bool()>& done, int timeoutMs = 2000)
{
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return done();
}

static void testPacer()
{
    int attempts = 0;
    QList<QByteArray> sent;
    RtpPacer pacer([&](const QByteArray& packet) {
        if (++attempts <= 2) return false;
        sent.append(packet);
        return true;
    });
    for (int i = 0; i < RtpPacer::MAX_QUEUE_PACKETS; ++i) CHECK(pacer.enqueue("old"));
    CHECK(!pacer.enqueue("overflow"));
    pacer.clear();
    CHECK(pacer.pendingPackets() == 0);
    CHECK(pacer.enqueue("a")); CHECK(pacer.enqueue("b")); CHECK(pacer.enqueue("c"));
    CHECK(waitFor([&]() { return pacer.pendingPackets() == 0; }));
    CHECK(attempts == 5);
    CHECK((sent == QList<QByteArray>{"a", "b", "c"}));
    CHECK(pacer.enqueue("cancelled"));
    pacer.clear();
    waitFor([]() { return false; }, 20);
    CHECK(sent.size() == 3);
    std::puts("PASS pacer: bound, backpressure retry, FIFO, cancellation");
}

static void testTcp()
{
    QTcpServer server;
    CHECK(server.listen(QHostAddress::LocalHost, 0));
    TcpClient client;
    client.setServerAddr("127.0.0.1", server.serverPort());
    CHECK(client.openNet());
    CHECK(server.hasPendingConnections() || server.waitForNewConnection(1000));
    std::unique_ptr<QTcpSocket> peer(server.nextPendingConnection());
    CHECK(peer != nullptr);
    CHECK(client.sendData("hello", 5));
    QByteArray wire;
    CHECK(waitFor([&]() { wire += peer->readAll(); return wire.size() == 9; }));
    int length = 0;
    std::memcpy(&length, wire.constData(), 4);
    CHECK(length == 5 && wire.mid(4) == "hello");
    QList<QByteArray> messages;
    QObject::connect(&client, &TcpClient::sig_dealData, [&](const char* bytes, int size) {
        messages.append(QByteArray(bytes, size));
    });
    peer->write(wire.left(2)); peer->flush();
    waitFor([]() { return false; }, 10);
    CHECK(messages.isEmpty());
    peer->write(wire.mid(2) + wire); peer->flush();
    CHECK(waitFor([&]() { return messages.size() == 2; }));
    CHECK(messages[0] == "hello" && messages[1] == "hello");
    client.closeNet();
    CHECK(waitFor([&]() { return !client.isConnected(); }));
    std::puts("PASS TCP: native length prefix, fragmented/coalesced reads, close");
}

static void testRtpLoopback()
{
    UdpClient txSocket, rxSocket;
    CHECK(txSocket.openNet()); CHECK(rxSocket.openNet());
    txSocket.setServerAddr("127.0.0.1", rxSocket.localPort());
    RtpClient tx(txSocket), rx(rxSocket);
    RtpRetrans cache;
    RtcpManager senderStats, receiverStats;
    tx.setRtpRetrans(&cache);
    tx.setRtcpManager(&senderStats);
    rx.setRtcpManager(&receiverStats);
    int audioFrames = 0, videoFrames = 0, audioSent = 0, videoSent = 0;
    QByteArray video(4096, char(0x55)); video[0] = char(0x65);
    QObject::connect(&tx, &RtpClient::packetSent, [&](unsigned ssrc) {
        if (ssrc == 100) ++audioSent;
        if (ssrc == 101) ++videoSent;
    });
    QByteArray probe(RtpPacketer::RTP_HEADER_SIZE, 0);
    auto* probeBytes = reinterpret_cast<unsigned char*>(probe.data());
    probeBytes[0] = 0x80; probeBytes[1] = PT_OPUS;
    qToBigEndian<quint32>(100, probeBytes + 8);
    CHECK(tx.sendPacket(probe.constData(), probe.size()));
    CHECK(audioSent == 0); // NAT probe is not a publish-success sample.
    auto audio = [&](unsigned ssrc, const QByteArray& data, qint64 ms, unsigned short seq) {
        CHECK(ssrc == 100 && data == "opus" && ms == 1234);
        CHECK(seq == audioFrames);
        ++audioFrames;
    };
    auto camera = [&](unsigned ssrc, const QByteArray& data, qint64 ms, unsigned short) {
        CHECK(ssrc == 101 && data == video && ms == 1234);
        ++videoFrames;
    };
    rx.registerSsrc(100, audio, {});
    rx.registerSsrc(101, {}, camera);
    CHECK(tx.sendFrame(video, PT_H264, 101, 1234));
    CHECK(tx.sendFrame("opus", PT_OPUS, 100, 1234));
    CHECK(audioSent == 1 && videoSent == 0); // Audio bypasses queued video.
    CHECK(waitFor([&]() { return audioFrames == 1 && videoFrames == 1; }));
    CHECK(videoSent > 1);
    CHECK(!cache.getPacket(101, 0).isEmpty());
    const QByteArray cached = cache.getPacket(101, 0);
    CHECK(tx.sendPacket(cached.constData(), cached.size()));
    CHECK(waitFor([&]() { return videoSent > 4; }));

    // Unknown audio is replayed when signaling registers its SSRC.
    rx.removeSsrc(100);
    CHECK(tx.sendFrame("opus", PT_OPUS, 100, 1234));
    waitFor([]() { return false; }, 20);
    CHECK(audioFrames == 1);
    rx.registerSsrc(100, audio, {});
    CHECK(audioFrames == 2);

    // RTCP routes to the manager, not an audio/video decoder.
    QByteArray sr(RtcpManager::SR_BYTES, 0);
    auto* raw = reinterpret_cast<unsigned char*>(sr.data());
    raw[0] = 0x80; raw[1] = 200;
    qToBigEndian<quint16>(6, raw + 2);
    qToBigEndian<quint32>(101, raw + 4);
    qToBigEndian<quint32>(3900000000U, raw + 8);
    qToBigEndian<quint32>(90000, raw + 16);
    CHECK(tx.sendPacket(sr.constData(), sr.size()));
    CHECK(waitFor([&]() { return receiverStats.senderToTimelineMs(101, 1000) >= 0; }));
    CHECK(videoFrames == 1);

    // Closing a socket cancels queued frames and resets the endpoint session.
    const int previousSent = videoSent;
    CHECK(tx.sendFrame(video, PT_H264, 101, 1234));
    txSocket.closeNet();
    CHECK(!tx.sendFrame("opus", PT_OPUS, 100, 1234));
    waitFor([]() { return false; }, 20);
    CHECK(videoSent == previousSent);
    CHECK(txSocket.openNet());
    rx.clearSsrcs();
    audioFrames = 0;
    rx.registerSsrc(100, audio, {});
    CHECK(tx.sendFrame("opus", PT_OPUS, 100, 1234));
    CHECK(waitFor([&]() { return audioFrames == 1; })); // sequence restarts at zero
    tx.setRtcpManager(nullptr); tx.setRtpRetrans(nullptr); rx.setRtcpManager(nullptr);
    std::puts("PASS UDP/RTP: fragmentation, SSRC routing, audio bypass, actual-send event, retransmit, RTCP, close/reopen");
}

static VideoFrame frame(unsigned ssrc, qint64 ms)
{
    return {YuvFrame{QByteArray(4, 'y'), QByteArray(1, 'u'), QByteArray(1, 'v')}, 2, 2, ms, ssrc};
}

static void testSync()
{
    AVSync sync;
    sync.setAudioClock([](unsigned ssrc) -> qint64 { return ssrc == 10 ? 1000 : 10000; });
    CHECK(sync.decide(11, 10, 1000, false) == AVSync::Render);
    CHECK(sync.decide(21, 20, 10000, false) == AVSync::Render);
    auto a = frame(11, 1000), b = frame(11, 1040), c = frame(11, 1080);
    CHECK(!sync.selectFrame(2, 10, false, a));
    CHECK(!sync.selectFrame(2, 10, false, b));
    CHECK(sync.selectFrame(2, 10, false, c));
    CHECK(c.ssrc == 11 && c.captureMs == 1000);
    sync.clearTrack(2);
    auto fresh = frame(11, 1120);
    CHECK(!sync.selectFrame(2, 10, false, fresh));
    // Layer switches cannot replay frames carrying the old SSRC.
    auto layer = frame(12, 1120);
    CHECK(!sync.selectFrame(2, 10, false, layer));
    sync.clear();
    std::puts("PASS AVSync: matching sender clock, centralized delay, clear, layer identity");
}

static void testPlaybackClock()
{
    AudioPlayback playback;
    CHECK(playback.initSynthetic());
    for (int i = 0; i < AudioPlayback::QUEUE_MIN; ++i)
        playback.pushFrame(QByteArray(AudioPlayback::FRAME_BYTES, 0), i % 2 ? 9000 : 1000, i % 2 ? 20 : 10);
    CHECK(waitFor([&]() { return playback.playbackTimeMs(10) == 1000 && playback.playbackTimeMs(20) == 9000; }));
    CHECK(playback.playbackTimeMs(30) == 0);
    // Muting one sender while another keeps speaking must not freeze its video.
    waitFor([]() { return false; }, 250);
    CHECK(playback.playbackTimeMs(10) == 0);
    for (int i = 0; i < AudioPlayback::QUEUE_MIN; ++i)
        playback.pushFrame(QByteArray(AudioPlayback::FRAME_BYTES, 0), 9000 + i * 20, 20);
    CHECK(waitFor([&]() { return playback.playbackTimeMs(20) > 0; }));
    AVSync sync;
    sync.setAudioClock([&](unsigned ssrc) { return playback.playbackTimeMs(ssrc); });
    CHECK(sync.decide(11, 10, 2000, false) == AVSync::Render);
    CHECK(sync.decide(14, 10, 2000, true) == AVSync::Render);
    playback.removeStream(20);
    CHECK(playback.playbackTimeMs(20) == 0);
    playback.stop();
    CHECK(playback.playbackTimeMs(10) == 0 && playback.playbackTimeMs(20) == 0);
    std::puts("PASS audio: per-SSRC playback progress and stop reset (synthetic device)");
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testTcp(); testPacer(); testRtpLoopback(); testSync(); testPlaybackClock();
    return 0;
}
