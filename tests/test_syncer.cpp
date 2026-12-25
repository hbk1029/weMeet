#include "media/sync/syncer.h"
#include "test_common.h"

static void testNoClockAndExactSyncWindow()
{
    Syncer syncer;
    qint64 audioMs = 0;
    int keyFrames = 0;
    syncer.setAudioClock([&](int) { return audioMs; });
    syncer.setKeyFrameCallback([&](int) { ++keyFrames; });

    // 无音频时钟（闭麦）→ 直接渲染
    TEST_CHECK(syncer.shouldRender(1, 100, 5000));

    // 精确边界：±SYNC_WINDOW_MS(200) 放行，±(SYNC_WINDOW_MS+1) 拦截
    audioMs = 1000;
    TEST_CHECK(syncer.shouldRender(1, 100, 1000 - Syncer::SYNC_WINDOW_MS));
    TEST_CHECK(syncer.shouldRender(1, 100, 1000 + Syncer::SYNC_WINDOW_MS));
    TEST_CHECK(!syncer.shouldRender(1, 100, 1000 - Syncer::SYNC_WINDOW_MS - 1));

    // 超前连跳多帧不触发关键帧请求
    for (int i = 0; i < Syncer::KEYFRAME_DROP_LIMIT + 1; ++i) {
        TEST_CHECK(!syncer.shouldRender(1, 100, 1000 + Syncer::SYNC_WINDOW_MS + 1 + i * 40));
    }
    TEST_CHECK(keyFrames == 0);
}

static void testLateDropAndKeyFrameCooldown()
{
    Syncer syncer;
    qint64 audioMs = 5000;
    int keyFrames = 0;
    syncer.setAudioClock([&](int) { return audioMs; });
    syncer.setKeyFrameCallback([&](int) { ++keyFrames; });

    // 连续落后 KEYFRAME_DROP_LIMIT(3) 帧触发第 1 次关键帧请求（lastKeyFrameMs = 4580）
    TEST_CHECK(!syncer.shouldRender(1, 100, 4500));
    TEST_CHECK(!syncer.shouldRender(1, 100, 4540));
    TEST_CHECK(!syncer.shouldRender(1, 100, 4580));
    TEST_CHECK(keyFrames == 1);

    // 冷却临界：4580 + 1999 = 6579（< 2000ms）抑制；4580 + 2000 = 6580 放行第 2 次请求
    audioMs = 7000;
    TEST_CHECK(!syncer.shouldRender(1, 100, 6500));
    TEST_CHECK(!syncer.shouldRender(1, 100, 6540));
    TEST_CHECK(!syncer.shouldRender(1, 100, 4580 + Syncer::KEYFRAME_COOLDOWN_MS - 1));
    TEST_CHECK(keyFrames == 1);

    TEST_CHECK(!syncer.shouldRender(1, 100, 6500));
    TEST_CHECK(!syncer.shouldRender(1, 100, 6540));
    TEST_CHECK(!syncer.shouldRender(1, 100, 4580 + Syncer::KEYFRAME_COOLDOWN_MS));
    TEST_CHECK(keyFrames == 2);
}

static void testAntiFreezeSsrcSwitchAndIsolation()
{
    Syncer syncer;
    qint64 audioMs = 1000;
    syncer.setAudioClock([&](int) { return audioMs; });

    // 前 MAX_SKIP_COUNT - 1 (11) 帧拦截，第 12 帧开启直通渲染防冻屏
    for (int i = 0; i < Syncer::MAX_SKIP_COUNT - 1; ++i) {
        TEST_CHECK(!syncer.shouldRender(1, 100, 2000 + i * 40));
    }
    TEST_CHECK(syncer.shouldRender(1, 100, 2500));  // 第 12 帧触发 directRender
    TEST_CHECK(syncer.shouldRender(1, 100, 2600));  // 保持直通

    // 多 userId 隔离：用户 2 独立计数，不受用户 1 直通影响
    TEST_CHECK(!syncer.shouldRender(2, 300, 2500));

    // 用户 1 重新对齐后自动退出直通，再次超前恢复拦截
    TEST_CHECK(syncer.shouldRender(1, 100, 1050));
    TEST_CHECK(!syncer.shouldRender(1, 100, 2000));

    // 切换 videoSsrc 重置计数；removeStream / clear 后也彻底重置
    for (int i = 0; i < Syncer::MAX_SKIP_COUNT - 1; ++i) {
        TEST_CHECK(!syncer.shouldRender(1, 200, 2000 + i * 40));
    }
    syncer.removeStream(1);
    TEST_CHECK(!syncer.shouldRender(1, 200, 2500));
    syncer.clear();
    TEST_CHECK(!syncer.shouldRender(2, 300, 2500));
}

int main()
{
    TEST_RUN(testNoClockAndExactSyncWindow);
    TEST_RUN(testLateDropAndKeyFrameCooldown);
    TEST_RUN(testAntiFreezeSsrcSwitchAndIsolation);
    TEST_SUMMARY("syncer");
}
