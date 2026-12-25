#include "network/rtcp/rtcp_manager.h"
#include "network/rtp/rtp_packeter.h"
#include "test_common.h"
#include <QtEndian>
#include <vector>

namespace {

constexpr int   RR_SIZE          = 32;
constexpr int   INIT_BITRATE     = 1000000;
constexpr int   MIN_BITRATE      = 100000;
constexpr int   CAMERA_STEP      = 100000;
constexpr int   SCREEN_STEP      = 150000;
constexpr int   RISE_CYCLES      = 3;
constexpr int   VIDEO_PAUSE_MS   = 1000;

QByteArray makeRrPacket(uint32_t reporterSsrc, uint32_t targetSsrc, uint8_t lossByte)
{
    QByteArray pkt(RR_SIZE, '\0');
    auto* buf = reinterpret_cast<unsigned char*>(pkt.data());
    buf[0] = 0x81;  // V=2, RC=1
    buf[1] = 201;   // RTCP RR
    qToBigEndian<quint16>(7, buf + 2);
    qToBigEndian<quint32>(reporterSsrc, buf + 4);
    qToBigEndian<quint32>(targetSsrc, buf + 8);
    buf[12] = lossByte;
    return pkt;
}

uint8_t readRrLoss(const QByteArray& pkt)
{
    return static_cast<uint8_t>(pkt[12]);
}

uint32_t readRrExtMaxSeq(const QByteArray& pkt)
{
    return qFromBigEndian<quint32>(reinterpret_cast<const unsigned char*>(pkt.constData()) + 16);
}

uint32_t readRrJitter(const QByteArray& pkt)
{
    return qFromBigEndian<quint32>(reinterpret_cast<const unsigned char*>(pkt.constData()) + 20);
}

void feedRr(RtcpManager& rtcp, const QByteArray& pkt)
{
    rtcp.onRtcpReceived(reinterpret_cast<const unsigned char*>(pkt.constData()), pkt.size());
}

} // namespace

static void testReceiverReportStatsAndIncrement()
{
    RtcpManager rtcp;
    std::vector<QByteArray> sent;
    QObject::connect(&rtcp, &RtcpManager::sig_sendPacket,
                     [&](const QByteArray& pkt) { sent.push_back(pkt); });

    // reporterSsrc == 0 时不发 RR
    rtcp.onRtpReceived(2001, 10, 9000, 1000, PT_CAMERA);
    rtcp.sendReceiverReports();
    TEST_CHECK(sent.empty());

    rtcp.setReporterSsrc(1001);
    // 收 seq = 10, 11, 13, 14（缺 12 → 1/5 丢包），第 4 包晚到 30ms 产生非零抖动
    rtcp.onRtpReceived(2001, 11, 12600, 1040, PT_CAMERA);
    rtcp.onRtpReceived(2001, 13, 19800, 1120, PT_CAMERA);
    rtcp.onRtpReceived(2001, 14, 23400, 1190, PT_CAMERA);

    rtcp.sendReceiverReports();
    TEST_CHECK(sent.size() == 1);
    TEST_CHECK(sent[0].size() == RR_SIZE);
    const auto* raw = reinterpret_cast<const unsigned char*>(sent[0].constData());
    TEST_CHECK(raw[0] == 0x81 && raw[1] == 201);
    TEST_CHECK(qFromBigEndian<quint32>(raw + 4) == 1001u);
    TEST_CHECK(qFromBigEndian<quint32>(raw + 8) == 2001u);
    TEST_CHECK(readRrLoss(sent[0]) == static_cast<uint8_t>((1 * 256) / 5));
    TEST_CHECK(readRrExtMaxSeq(sent[0]) == 14u);
    TEST_CHECK(readRrJitter(sent[0]) > 0u);

    // 本周期无新包：跳过不发假 0% RR
    rtcp.sendReceiverReports();
    TEST_CHECK(sent.size() == 1);

    // 下一周期全收到无丢包（15, 16）→ 增量丢包率归零（非累计）
    rtcp.onRtpReceived(2001, 15, 27000, 1230, PT_CAMERA);
    rtcp.onRtpReceived(2001, 16, 30600, 1270, PT_CAMERA);
    rtcp.sendReceiverReports();
    TEST_CHECK(sent.size() == 2);
    TEST_CHECK(readRrLoss(sent[1]) == 0);
}

static void testSeqWrapAndPauseReset()
{
    RtcpManager rtcp;
    rtcp.setReporterSsrc(1001);
    std::vector<QByteArray> sent;
    QObject::connect(&rtcp, &RtcpManager::sig_sendPacket,
                     [&](const QByteArray& pkt) { sent.push_back(pkt); });

    // 16-bit 序号回绕 65535 -> 0 -> 1，并穿插迟到旧包 65535 不倒退 maxSeq
    rtcp.onRtpReceived(2002, 65534,  9000, 1000, PT_CAMERA);
    rtcp.onRtpReceived(2002, 65535, 12600, 1040, PT_CAMERA);
    rtcp.onRtpReceived(2002,     0, 16200, 1080, PT_CAMERA);
    rtcp.onRtpReceived(2002, 65535, 12600, 1090, PT_CAMERA);  // 迟到包
    rtcp.onRtpReceived(2002,     1, 19800, 1120, PT_CAMERA);
    rtcp.sendReceiverReports();
    TEST_CHECK(sent.size() == 1);
    TEST_CHECK(readRrExtMaxSeq(sent[0]) == ((1u << 16) | 1u));
    TEST_CHECK(readRrLoss(sent[0]) == 0);

    // 视频断流 999ms 不重置 vs >=1000ms 重置基准（避免切档误报高丢包）
    rtcp.onRtpReceived(2003, 10, 9000, 1000, PT_CAMERA);
    rtcp.onRtpReceived(2003, 500, 144000, 1000 + VIDEO_PAUSE_MS, PT_CAMERA);
    rtcp.onRtpReceived(2003, 501, 147600, 1000 + VIDEO_PAUSE_MS + 40, PT_CAMERA);
    rtcp.sendReceiverReports();
    TEST_CHECK(sent.size() == 2);
    TEST_CHECK(readRrLoss(sent[1]) == 0);
}

static void testAimdBitrateAndMultiBlockRr()
{
    RtcpManager rtcp;
    rtcp.addLocalStream(3001, STREAM_CAMERA, INIT_BITRATE);
    rtcp.addLocalStream(3002, STREAM_SCREEN, INIT_BITRATE);
    rtcp.addLocalStream(3003, STREAM_AUDIO,  INIT_BITRATE);  // 音频应被忽略

    std::map<uint32_t, int> bitrate;
    std::map<uint32_t, int> changes;
    bitrate[3001] = INIT_BITRATE;
    bitrate[3002] = INIT_BITRATE;
    QObject::connect(&rtcp, &RtcpManager::sig_bitrateChanged,
                     [&](uint32_t ssrc, int bps) {
                         bitrate[ssrc] = bps;
                         ++changes[ssrc];
                     });

    // 必须先送 10% 差报告，再送 1% 好报告，验证 std::max 保留最差丢包率（防假通过）
    const QByteArray badRr    = makeRrPacket(5001, 3001, 26);  // ~10.2% (>5%)
    const QByteArray goodRr   = makeRrPacket(5002, 3001, 2);   // ~0.8%  (<2%)
    const QByteArray midRr    = makeRrPacket(5001, 3001, 8);   // ~3.1%  ([2%, 5%] 稳定区)
    const QByteArray zeroRr   = makeRrPacket(5001, 3001, 0);
    const QByteArray scrBadRr = makeRrPacket(5001, 3002, 26);
    const QByteArray scrZero  = makeRrPacket(5001, 3002, 0);

    feedRr(rtcp, badRr);
    feedRr(rtcp, goodRr);
    rtcp.adjustBitrates();
    TEST_CHECK(bitrate[3001] == 800000 && changes[3001] == 1);

    // 无新 RR 时再次 adjustBitrates 不应重复计次
    rtcp.adjustBitrates();
    TEST_CHECK(bitrate[3001] == 800000 && changes[3001] == 1);

    // 中间稳定区 [2%, 5%] 打断低丢包连击：2 次 0% -> 1 次 3.1% -> 再 2 次 0% 不升码率
    for (int i = 0; i < RISE_CYCLES - 1; ++i) { feedRr(rtcp, zeroRr); rtcp.adjustBitrates(); }
    feedRr(rtcp, midRr);
    rtcp.adjustBitrates();
    for (int i = 0; i < RISE_CYCLES - 1; ++i) { feedRr(rtcp, zeroRr); rtcp.adjustBitrates(); }
    TEST_CHECK(bitrate[3001] == 800000 && changes[3001] == 1);

    // 第 3 次 0% 触发摄像头加性升码率 +CAMERA_STEP（800k -> 900k）
    feedRr(rtcp, zeroRr);
    rtcp.adjustBitrates();
    TEST_CHECK(bitrate[3001] == 800000 + CAMERA_STEP && changes[3001] == 2);

    // 屏幕流：先降到 800k，连 3 次 0% 按 SCREEN_STEP(+150k) 升到 950k，再连 3 次封顶于 1000k
    feedRr(rtcp, scrBadRr);
    rtcp.adjustBitrates();
    TEST_CHECK(bitrate[3002] == 800000);
    for (int i = 0; i < RISE_CYCLES; ++i) { feedRr(rtcp, scrZero); rtcp.adjustBitrates(); }
    TEST_CHECK(bitrate[3002] == 800000 + SCREEN_STEP);
    for (int i = 0; i < RISE_CYCLES * 2; ++i) { feedRr(rtcp, scrZero); rtcp.adjustBitrates(); }
    TEST_CHECK(bitrate[3002] == INIT_BITRATE);

    // 含 2 个 Report Block（RC=2）的多块 RR 报文解析 + 持续高丢包不跌穿 MIN_BITRATE
    QByteArray multiRr(8 + 24 * 2, '\0');
    auto* mbuf = reinterpret_cast<unsigned char*>(multiRr.data());
    mbuf[0] = 0x82;  // V=2, RC=2
    mbuf[1] = 201;
    qToBigEndian<quint32>(5001, mbuf + 4);
    qToBigEndian<quint32>(3001, mbuf + 8);
    mbuf[12] = 26;
    qToBigEndian<quint32>(3002, mbuf + 32);
    mbuf[36] = 26;
    feedRr(rtcp, multiRr);
    rtcp.adjustBitrates();
    TEST_CHECK(bitrate[3001] == 720000 && bitrate[3002] == 800000);

    for (int i = 0; i < 20; ++i) { feedRr(rtcp, badRr); rtcp.adjustBitrates(); }
    TEST_CHECK(bitrate[3001] == MIN_BITRATE);

    // 截断/非法 RR 包安全忽略
    const QByteArray truncated(10, static_cast<char>(0x81));
    feedRr(rtcp, truncated);
    TEST_CHECK(changes.find(3003) == changes.end());
}

int main()
{
    TEST_RUN(testReceiverReportStatsAndIncrement);
    TEST_RUN(testSeqWrapAndPauseReset);
    TEST_RUN(testAimdBitrateAndMultiBlockRr);
    TEST_SUMMARY("rtcp_manager");
}
