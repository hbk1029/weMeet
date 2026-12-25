#include "network/rtp/rtp_packeter.h"
#include "test_common.h"

namespace {

constexpr unsigned short TEST_MTU       = 1200;
constexpr int            MAX_SINGLE_LEN = TEST_MTU - RtpPacketer::RTP_HEADER_SIZE;
constexpr int            MAX_FU_PAYLOAD = TEST_MTU - RtpPacketer::RTP_HEADER_SIZE - 2;

QByteArray makeNalu(unsigned char headerByte, int totalLen, char fillBase)
{
    QByteArray nalu(totalLen, '\0');
    nalu[0] = static_cast<char>(headerByte);
    for (int i = 1; i < totalLen; ++i) {
        nalu[i] = static_cast<char>((fillBase + i * 31) & 0xFF);
    }
    return nalu;
}

RtpPacket unpackOne(const QByteArray& pkt, std::map<unsigned int, FuABuffer>& buffers)
{
    return RtpPacketer::unpack(
        reinterpret_cast<const unsigned char*>(pkt.constData()), pkt.size(), buffers);
}

} // namespace

static void testAudioSinglePacketIncludingToc28()
{
    // 回归测试：Opus 合法 TOC 字节 0x1C / 0xFC 低 5 位恰为 28（FU-A 类型值），不能被误当成 H.264 FU-A 吞掉
    const unsigned char tocBytes[3] = {0x48, 0x1C, 0xFC};
    unsigned short seq = 40;
    std::map<unsigned int, FuABuffer> buffers;

    for (int i = 0; i < 3; ++i) {
        QByteArray opus(32, static_cast<char>(0x5A + i));
        opus[0] = static_cast<char>(tocBytes[i]);
        const unsigned short expectSeq = seq;
        const QList<QByteArray> pkts = RtpPacketer::pack(
            reinterpret_cast<const unsigned char*>(opus.constData()),
            opus.size(), PT_AUDIO, seq, 9600u + static_cast<unsigned int>(i * 960), 12345u, TEST_MTU);

        TEST_CHECK(pkts.size() == 1);
        TEST_CHECK(seq == static_cast<unsigned short>(expectSeq + 1));
        const RtpPacket out = unpackOne(pkts[0], buffers);
        TEST_CHECK(out.header.pt == PT_AUDIO);
        TEST_CHECK(out.header.seq == expectSeq);
        TEST_CHECK(out.header.ssrc == 12345u);
        TEST_CHECK(out.payload == opus);
    }
}

static void testRtcpDetectAndShortPacketGuard()
{
    const unsigned char validRr[4]  = {0x81, 201, 0x00, 0x01};
    const unsigned char pt199[4]    = {0x80, 199, 0x00, 0x01};
    const unsigned char pt200[4]    = {0x80, 200, 0x00, 0x01};
    const unsigned char pt204[4]    = {0x80, 204, 0x00, 0x01};
    const unsigned char pt205[4]    = {0x80, 205, 0x00, 0x01};
    const unsigned char badVer[4]   = {0x40, 201, 0x00, 0x01};
    TEST_CHECK(RtpPacketer::isRtcp(validRr, 4));
    TEST_CHECK(!RtpPacketer::isRtcp(validRr, 3));
    TEST_CHECK(!RtpPacketer::isRtcp(pt199, 4));
    TEST_CHECK(RtpPacketer::isRtcp(pt200, 4));
    TEST_CHECK(RtpPacketer::isRtcp(pt204, 4));
    TEST_CHECK(!RtpPacketer::isRtcp(pt205, 4));
    TEST_CHECK(!RtpPacketer::isRtcp(badVer, 4));

    std::map<unsigned int, FuABuffer> buffers;
    const QByteArray tooShort(RtpPacketer::RTP_HEADER_SIZE - 1, '\0');
    TEST_CHECK(unpackOne(tooShort, buffers).payload.isEmpty());
}

static void testMtuBoundaryAndFuAReorder()
{
    unsigned short seq = 100;
    std::map<unsigned int, FuABuffer> buffers;

    // 刚好等于 MTU - RTP_HEADER_SIZE（1188B）→ 单包；多 1 字节（1189B）→ 2 片 FU-A
    const QByteArray exactSingle = makeNalu(0x41, MAX_SINGLE_LEN, 1);
    const auto singlePkts = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(exactSingle.constData()),
        exactSingle.size(), PT_CAMERA, seq, 3600u, 7777u, TEST_MTU);
    TEST_CHECK(singlePkts.size() == 1);
    TEST_CHECK(unpackOne(singlePkts[0], buffers).payload == exactSingle);

    const QByteArray minFuA = makeNalu(0x41, MAX_SINGLE_LEN + 1, 2);
    const auto twoPkts = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(minFuA.constData()),
        minFuA.size(), PT_CAMERA, seq, 7200u, 7777u, TEST_MTU);
    TEST_CHECK(twoPkts.size() == 2);

    // 构造 3 片 FU-A 的 IDR NALU（0x65：F=0, NRI=3, Type=5），乱序 [1, 2, 0] 重组
    const QByteArray idr = makeNalu(0x65, 1 + MAX_FU_PAYLOAD * 2 + 100, 3);
    const auto threePkts = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(idr.constData()),
        idr.size(), PT_CAMERA, seq, 10800u, 7777u, TEST_MTU);
    TEST_CHECK(threePkts.size() == 3);

    const int order[3] = {1, 2, 0};
    RtpPacket out;
    for (int i = 0; i < 3; ++i) {
        out = unpackOne(threePkts[order[i]], buffers);
        if (i < 2) TEST_CHECK(out.payload.isEmpty());
    }
    TEST_CHECK(out.payload == idr);
    TEST_CHECK(out.header.ssrc == 7777u && out.header.timestamp == 10800u);
}

static void testFuASeqWrapAround()
{
    const QByteArray idr = makeNalu(0x65, 1 + MAX_FU_PAYLOAD * 2 + 50, 7);
    unsigned short seq = 65535;  // 3 片序号横跨 65535 -> 0 -> 1
    const auto pkts = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(idr.constData()),
        idr.size(), PT_CAMERA, seq, 90000u, 8888u, TEST_MTU);
    TEST_CHECK(pkts.size() == 3 && seq == 2);

    std::map<unsigned int, FuABuffer> buffers;
    TEST_CHECK(unpackOne(pkts[2], buffers).payload.isEmpty());
    TEST_CHECK(unpackOne(pkts[0], buffers).payload.isEmpty());
    const RtpPacket out = unpackOne(pkts[1], buffers);
    TEST_CHECK(out.payload == idr);
}

static void testFuALateOldFrameAndCleanup()
{
    const QByteArray frame1 = makeNalu(0x41, 1 + MAX_FU_PAYLOAD * 2 + 20, 'A');
    const QByteArray frame2 = makeNalu(0x41, 1 + MAX_FU_PAYLOAD * 2 + 20, 'B');

    unsigned short seq = 10;
    const auto pkts1 = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(frame1.constData()),
        frame1.size(), PT_CAMERA, seq, 9000u, 9999u, TEST_MTU);
    const auto pkts2 = RtpPacketer::pack(
        reinterpret_cast<const unsigned char*>(frame2.constData()),
        frame2.size(), PT_CAMERA, seq, 12600u, 9999u, TEST_MTU);
    TEST_CHECK(pkts1.size() == 3 && pkts2.size() == 3);

    std::map<unsigned int, FuABuffer> buffers;
    // (a) frame1 先到首片，随后 frame2 完整交付 → 清理旧半帧，frame1 仅补后续片被拒
    TEST_CHECK(unpackOne(pkts1[0], buffers).payload.isEmpty());
    RtpPacket out2;
    for (const auto& p : pkts2) out2 = unpackOne(p, buffers);
    TEST_CHECK(out2.payload == frame2);
    TEST_CHECK(unpackOne(pkts1[1], buffers).payload.isEmpty());
    TEST_CHECK(unpackOne(pkts1[2], buffers).payload.isEmpty());

    // (b) 完整旧帧 frame1（全部 3 片）迟到 → 真正命中 lastDeliveredTimestamp 过期拦截分支
    for (const auto& p : pkts1) {
        TEST_CHECK(unpackOne(p, buffers).payload.isEmpty());
    }
    // (c) 重复到达同时间戳 frame2（<= 0 等号边界）也必须拦截
    for (const auto& p : pkts2) {
        TEST_CHECK(unpackOne(p, buffers).payload.isEmpty());
    }
}

int main()
{
    TEST_RUN(testAudioSinglePacketIncludingToc28);
    TEST_RUN(testRtcpDetectAndShortPacketGuard);
    TEST_RUN(testMtuBoundaryAndFuAReorder);
    TEST_RUN(testFuASeqWrapAround);
    TEST_RUN(testFuALateOldFrameAndCleanup);
    TEST_SUMMARY("rtp_packeter");
}
