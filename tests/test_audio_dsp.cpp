#include "media/audio/audio_dsp.h"
#include "test_common.h"
#include <cmath>
#include <vector>

namespace {

constexpr int    SAMPLE_RATE = 48000;
constexpr int    SAMPLES     = 960;
constexpr double PI          = 3.14159265358979323846;

double frameRms(const std::vector<spx_int16_t>& pcm)
{
    double sumSq = 0.0;
    for (spx_int16_t s : pcm) {
        sumSq += static_cast<double>(s) * s;
    }
    return std::sqrt(sumSq / static_cast<double>(pcm.size()));
}

} // namespace

static void testInitValidationAndReinit()
{
    AudioDsp dsp;
    TEST_CHECK(!dsp.init(0, SAMPLES));
    TEST_CHECK(!dsp.init(SAMPLE_RATE, 0));
    TEST_CHECK(dsp.init(SAMPLE_RATE, SAMPLES));
    TEST_CHECK(!dsp.init(SAMPLE_RATE, SAMPLES / 2));  // 重复 init 拒绝

    dsp.destroy();
    dsp.destroy();  // 重复 destroy 安全

    // 销毁后调用处理接口安全空操作
    std::vector<spx_int16_t> frame(SAMPLES, 100);
    dsp.pushPlayback(frame.data());
    dsp.processCapture(frame.data());

    // 销毁后允许重新 init（对应退会再入会生命周期）
    TEST_CHECK(dsp.init(SAMPLE_RATE, SAMPLES));
    dsp.destroy();
}

static void testReferenceQueueAnd3AProcess()
{
    AudioDsp dsp;
    TEST_CHECK(dsp.init(SAMPLE_RATE, SAMPLES));

    std::vector<spx_int16_t> playbackFrame(SAMPLES, 0);
    std::vector<spx_int16_t> captureFrame(SAMPLES, 0);

    // 超过 MAX_QUEUE_FRAMES（30）写入，验证环形覆盖不越界
    for (int i = 0; i < AudioDsp::MAX_QUEUE_FRAMES + 5; ++i) {
        dsp.pushPlayback(playbackFrame.data());
    }

    // 处理超过队列容量的帧数：前 30 帧消费参考队列，后续帧自动切 m_silenceFrame；验证正弦波经 3A 后仍保持活性非静音
    double lastRms = 0.0;
    for (int f = 0; f < AudioDsp::MAX_QUEUE_FRAMES + 10; ++f) {
        for (int i = 0; i < SAMPLES; ++i) {
            const double t = (f * SAMPLES + i) / static_cast<double>(SAMPLE_RATE);
            captureFrame[i] = static_cast<spx_int16_t>(std::sin(2.0 * PI * 440.0 * t) * 8000.0);
        }
        dsp.processCapture(captureFrame.data());
        lastRms = frameRms(captureFrame);
    }
    TEST_CHECK(lastRms > 500.0);

    dsp.pushPlayback(nullptr);
    dsp.processCapture(nullptr);
    dsp.destroy();
}

int main()
{
    TEST_RUN(testInitValidationAndReinit);
    TEST_RUN(testReferenceQueueAnd3AProcess);
    TEST_SUMMARY("audio_dsp");
}
