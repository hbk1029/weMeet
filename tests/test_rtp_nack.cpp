#include "network/rtp/rtp_nack.h"
#include "test_common.h"
#include <vector>

namespace {

struct NackEvent {
    unsigned int   ssrc;
    unsigned short firstLost;
    unsigned short count;
};

} // namespace

static void testSendCacheWrapAndClean()
{
    RtpNack nack;
    const QByteArray pkt0("pkt-0");
    const QByteArray pkt256("pkt-256");

    nack.savePacket(100, 0, pkt0);
    TEST_CHECK(nack.getPacket(100, 0) == pkt0);
    TEST_CHECK(nack.getPacket(100, 1).isEmpty());
    TEST_CHECK(nack.getPacket(999, 0).isEmpty());

    // seq + MAX_BUFFER_SIZE(256) 落在同一槽位，覆写后旧序号必须 miss
    const unsigned short wrapped = static_cast<unsigned short>(RtpNack::MAX_BUFFER_SIZE);
    nack.savePacket(100, wrapped, pkt256);
    TEST_CHECK(nack.getPacket(100, wrapped) == pkt256);
    TEST_CHECK(nack.getPacket(100, 0).isEmpty());

    nack.cleanSsrc(100);
    TEST_CHECK(nack.getPacket(100, wrapped).isEmpty());
}

static void testInWindowReorderAndConfirmedLoss()
{
    RtpNack nack;
    std::vector<NackEvent> nacks;
    int keyFrames = 0;
    QObject::connect(&nack, &RtpNack::sig_sendNack,
                     [&](unsigned int ssrc, unsigned short first, unsigned short cnt) {
                         nacks.push_back({ssrc, first, cnt});
                     });
    QObject::connect(&nack, &RtpNack::sig_requestKeyFrame,
                     [&](unsigned int) { ++keyFrames; });

    // 1. 乱序在 16 包窗口内补签到：0, 2, 1, 3..19 不应误报丢包
    nack.onPacketReceived(10, 0);
    nack.onPacketReceived(10, 2);
    nack.onPacketReceived(10, 1);  // 补签到
    for (unsigned short s = 3; s <= 20; ++s) {
        nack.onPacketReceived(10, s);
    }
    TEST_CHECK(nacks.empty() && keyFrames == 0);

    // 2. 缺包 21 和 22，继续推进直到挤出 REORDER_WINDOW(16) → 确认丢包并触发 NACK
    //    在 seq=37 到来时（delta=1, maxSeq 从 36 -> 37），bit15 = 36-15 = 21 首次被挤出
    for (unsigned short s = 23; s <= 37; ++s) {
        nack.onPacketReceived(10, s);
    }
    TEST_CHECK(nacks.size() == 1);
    TEST_CHECK(nacks[0].ssrc == 10 && nacks[0].firstLost == 21 && nacks[0].count == 1);
    // 紧邻 0ms 内推进 38（挤出 22）受 MIN_NACK_INTERVAL_MS(200ms) 限速拦截，不刷屏
    nack.onPacketReceived(10, 38);
    TEST_CHECK(nacks.size() == 1 && keyFrames == 0);
}

static void testDelta16AndSeqWrapAround()
{
    RtpNack nack;
    std::vector<NackEvent> nacks;
    QObject::connect(&nack, &RtpNack::sig_sendNack,
                     [&](unsigned int ssrc, unsigned short first, unsigned short cnt) {
                         nacks.push_back({ssrc, first, cnt});
                     });

    // 横跨 65535 -> 0，缺 65535 与 0，在 delta == REORDER_WINDOW(16) 时一次挤出（无移位 UB）
    nack.onPacketReceived(20, 65534);
    nack.onPacketReceived(20, 1);
    // 此时 maxSeq = 1，65535(bit2) 与 0(bit1) 为 0，validBits = 4；再跳 delta == 16 到 17
    nack.onPacketReceived(20, static_cast<unsigned short>(1 + RtpNack::REORDER_WINDOW));
    TEST_CHECK(nacks.size() == 1);
    TEST_CHECK(nacks[0].firstLost == 65535 && nacks[0].count == 2);
}

static void testBurstGapNackVsKeyFrame()
{
    RtpNack nack;
    std::vector<NackEvent> nacks;
    int keyFrames = 0;
    QObject::connect(&nack, &RtpNack::sig_sendNack,
                     [&](unsigned int ssrc, unsigned short first, unsigned short cnt) {
                         nacks.push_back({ssrc, first, cnt});
                     });
    QObject::connect(&nack, &RtpNack::sig_requestKeyFrame,
                     [&](unsigned int) { ++keyFrames; });

    // gap == MAX_NACK_COUNT(30) → 发 NACK（delta = 31, 缺 101..130）
    nack.onPacketReceived(30, 100);
    nack.onPacketReceived(30, static_cast<unsigned short>(100 + RtpNack::MAX_NACK_COUNT + 1));
    TEST_CHECK(nacks.size() == 1 && keyFrames == 0);
    TEST_CHECK(nacks[0].firstLost == 101 && nacks[0].count == RtpNack::MAX_NACK_COUNT);

    // gap == MAX_NACK_COUNT + 1 (31) → 超过上限，直接请求关键帧
    nack.onPacketReceived(40, 200);
    nack.onPacketReceived(40, static_cast<unsigned short>(200 + RtpNack::MAX_NACK_COUNT + 2));
    TEST_CHECK(keyFrames == 1);

    // 0ms 内紧邻再次大丢包受 MIN_KEYFRAME_INTERVAL_MS(500ms) 限速拦截
    nack.onPacketReceived(40, 400);
    TEST_CHECK(keyFrames == 1);
}

int main()
{
    TEST_RUN(testSendCacheWrapAndClean);
    TEST_RUN(testInWindowReorderAndConfirmedLoss);
    TEST_RUN(testDelta16AndSeqWrapAround);
    TEST_RUN(testBurstGapNackVsKeyFrame);
    TEST_SUMMARY("rtp_nack");
}
