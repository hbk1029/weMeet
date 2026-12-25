#include "net/quality_control.h"
#include "test_common.h"

namespace {

constexpr int      DOWN_STREAK       = 2;
constexpr int      UP_STREAK         = 5;
constexpr uint64_t REPORT_TIMEOUT_MS = 10000;

} // namespace

static void testLossAndJitterThresholds()
{
    QualityControl qc;
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));
    TEST_CHECK(!qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));

    // 严格不等号边界：loss == 0.08、jitter == 50.0 不算差，连续 2 次也不降
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 10, 0.08f, 50.0f, 1000);
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 20, 0.08f, 50.0f, 2000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));

    // 降级连击打断：1 次高丢包 + 1 次正常 → streak 归零，再来 1 次高丢包仍不降
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 30, 0.10f, 5.0f, 3000);
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 40, 0.01f, 5.0f, 4000);
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 50, 0.10f, 5.0f, 5000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));

    // 紧接着第 2 次高丢包（连击满 DOWN_STREAK = 2）→ 降标清
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 60, 0.10f, 5.0f, 6000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));

    // 标清下高抖动（jitter >= 20）或 loss == 0.02 均不能累计升回高清
    for (int i = 1; i <= UP_STREAK; ++i) {
        qc.onReport(102, STREAM_CAMERA, QUALITY_LOW, 100 + i, 0.0f, 20.0f, 7000 + i * 1000);
    }
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));

    // 4 次好网后被 1 次 loss == 0.02 打断 → 再连 5 次好网才升回高清
    for (int i = 1; i < UP_STREAK; ++i) {
        qc.onReport(102, STREAM_CAMERA, QUALITY_LOW, 200 + i, 0.0f, 5.0f, 13000 + i * 1000);
    }
    qc.onReport(102, STREAM_CAMERA, QUALITY_LOW, 210, 0.02f, 5.0f, 18000);
    for (int i = 1; i < UP_STREAK; ++i) {
        qc.onReport(102, STREAM_CAMERA, QUALITY_LOW, 220 + i, 0.0f, 5.0f, 19000 + i * 1000);
        TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));
    }
    qc.onReport(102, STREAM_CAMERA, QUALITY_LOW, 230, 0.0f, 5.0f, 24000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));

    // 纯高抖动（loss == 0, jitter > 50）连续 2 次同样触发降标清
    for (int i = 1; i <= DOWN_STREAK; ++i) {
        qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 300 + i, 0.0f, 60.0f, 25000 + i * 1000);
    }
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));
}

static void testIgnoreRulesForgetAndIsolation()
{
    QualityControl qc;

    // 1. STREAM_AUDIO 与非当前档位（当前 HIGH 却报 LOW）全部忽略，且不刷新超时基线
    qc.onReport(100, STREAM_AUDIO,  QUALITY_HIGH, 10, 0.50f, 99.0f, 1000);
    qc.onReport(100, STREAM_AUDIO,  QUALITY_HIGH, 20, 0.50f, 99.0f, 2000);
    qc.onReport(102, STREAM_CAMERA, QUALITY_LOW,  10, 0.50f, 99.0f, 3000);
    qc.onReport(102, STREAM_CAMERA, QUALITY_LOW,  20, 0.50f, 99.0f, 4000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));
    qc.checkTimeout(50000);  // 上述均被忽略，m_lastReportMs 仍为 0，不应超时降级
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));

    // 2. 重复 maxSeq 忽略；forgetSsrc 后相同 maxSeq 重新生效
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 50, 0.20f, 80.0f, 1000);
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 50, 0.20f, 80.0f, 2000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));
    qc.forgetSsrc(101);
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 50, 0.20f, 80.0f, 3000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));

    // 3. 摄像头降标清不影响屏幕共享仍保持高清
    TEST_CHECK(qc.allowVideo(STREAM_SCREEN, QUALITY_HIGH));
}

static void testReportTimeoutAndUnderflowGuard()
{
    QualityControl qc;

    // 刚进会未发过第一份报告时不误降级
    qc.checkTimeout(50000);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));

    const uint64_t t0 = 10000;
    qc.onReport(101, STREAM_CAMERA, QUALITY_HIGH, 10, 0.0f, 5.0f, t0);

    // nowMs < m_lastReportMs 防无符号下溢；恰好 t0 + 10000ms 不降；超过 10000ms 双降
    qc.checkTimeout(t0 - 1000);
    qc.checkTimeout(t0 + REPORT_TIMEOUT_MS);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_HIGH));
    TEST_CHECK(qc.allowVideo(STREAM_SCREEN, QUALITY_HIGH));

    qc.checkTimeout(t0 + REPORT_TIMEOUT_MS + 1);
    TEST_CHECK(qc.allowVideo(STREAM_CAMERA, QUALITY_LOW));
    TEST_CHECK(qc.allowVideo(STREAM_SCREEN, QUALITY_LOW));
}

int main()
{
    TEST_RUN(testLossAndJitterThresholds);
    TEST_RUN(testIgnoreRulesForgetAndIsolation);
    TEST_RUN(testReportTimeoutAndUnderflowGuard);
    TEST_SUMMARY("quality_control");
}
