#include "media/audio/audio_decoder.h"
#include "media/audio/audio_jitter_buffer.h"
#include "test_common.h"
#include <cmath>
#include <cstdint>

extern "C" {
#include <opus.h>
}

namespace {

constexpr int    SAMPLE_RATE  = 48000;
constexpr int    SAMPLES      = 960;
constexpr int    CHANNELS     = 1;
constexpr int    FRAME_BYTES  = SAMPLES * AudioDecoder::SAMPLE_BYTES;
constexpr int    FRAME_MS     = 20;
constexpr double PI           = 3.14159265358979323846;
constexpr double TONE_AMP     = 16000.0;
constexpr double TONE_MIN_RMS = 3000.0;
constexpr double PLC_MIN_RMS  = 500.0;

OpusEncoder* g_encoder = nullptr;

QByteArray encodeTone(double freqHz, int frameIndex)
{
    opus_int16 pcm[SAMPLES];
    for (int i = 0; i < SAMPLES; ++i) {
        const double t = (frameIndex * SAMPLES + i) / static_cast<double>(SAMPLE_RATE);
        pcm[i] = static_cast<opus_int16>(std::sin(2.0 * PI * freqHz * t) * TONE_AMP);
    }
    unsigned char out[4000];
    const int bytes = opus_encode(g_encoder, pcm, SAMPLES, out, sizeof(out));
    return (bytes > 0) ? QByteArray(reinterpret_cast<const char*>(out), bytes) : QByteArray();
}

double pcmRms(const QByteArray& pcm)
{
    const int count = pcm.size() / AudioDecoder::SAMPLE_BYTES;
    if (count <= 0) return 0.0;
    const auto* samples = reinterpret_cast<const int16_t*>(pcm.constData());
    double sumSq = 0.0;
    for (int i = 0; i < count; ++i) {
        sumSq += static_cast<double>(samples[i]) * samples[i];
    }
    return std::sqrt(sumSq / count);
}

} // namespace

static void testDecoderAndInitValidation()
{
    AudioDecoder dec;
    TEST_CHECK(dec.decode(QByteArray("abc")).isEmpty());
    TEST_CHECK(dec.decodePlc().isEmpty());
    TEST_CHECK(!dec.init(SAMPLE_RATE, 0, CHANNELS));
    TEST_CHECK(!dec.init(SAMPLE_RATE, AudioDecoder::MAX_SAMPLES + 1, CHANNELS));
    TEST_CHECK(!dec.init(12345, SAMPLES, CHANNELS));
    TEST_CHECK(dec.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    TEST_CHECK(dec.decode(QByteArray()).isEmpty());

    AudioJitterBuffer jb;
    TEST_CHECK(jb.pop().isEmpty());
    TEST_CHECK(!jb.init(SAMPLE_RATE, 0, CHANNELS));
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    TEST_CHECK(jb.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES);
    // 坏载荷解码失败时返回空且不更新 playbackMs
    const QByteArray corrupt(3, static_cast<char>(0xFF));
    jb.push(corrupt, 1000, 1, 1000);
    jb.push(corrupt, 1020, 2, 1020);
    jb.push(corrupt, 1040, 3, 1040);
    TEST_CHECK(jb.pop().isEmpty());
    TEST_CHECK(jb.getPlaybackMs() == 0);
}

static void testPrebufferReorderAndDuplicate()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    TEST_CHECK(jb.pop().isEmpty());
    TEST_CHECK(jb.getPlaybackMs() == 0);

    // 同一序号重复推入 3 次不应凑满默认目标帧数起播
    const QByteArray pkt0 = encodeTone(440.0, 0);
    jb.push(pkt0, 1000, 100, 1000);
    jb.push(pkt0, 1000, 100, 1000);
    jb.push(pkt0, 1000, 100, 1000);
    TEST_CHECK(jb.pop().isEmpty());

    // 乱序推入 102, 101 凑齐 DEFAULT_TARGET_FRAMES = 3 帧 → 按 100 -> 101 -> 102 严格有序输出
    jb.push(encodeTone(440.0, 2), 1040, 102, 1040);
    TEST_CHECK(jb.pop().isEmpty());
    jb.push(encodeTone(440.0, 1), 1020, 101, 1045);

    const QByteArray f0 = jb.pop();
    TEST_CHECK(f0.size() == FRAME_BYTES);
    TEST_CHECK(jb.getPlaybackMs() == 1000);
    TEST_CHECK(pcmRms(f0) > TONE_MIN_RMS);

    const QByteArray f1 = jb.pop();
    TEST_CHECK(f1.size() == FRAME_BYTES);
    TEST_CHECK(jb.getPlaybackMs() == 1020);

    // 已播放到 102 时收到迟到包 100 → 丢弃
    jb.push(pkt0, 1000, 100, 1060);
    const QByteArray f2 = jb.pop();
    TEST_CHECK(f2.size() == FRAME_BYTES);
    TEST_CHECK(jb.getPlaybackMs() == 1040);
}

static void testSeqWrapAround()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));

    // 跨 65535 -> 0 归零，且故意让 0 先于 65535 到达（交界乱序）
    jb.push(encodeTone(440.0, 0), 2000, 65534, 2000);
    jb.push(encodeTone(440.0, 2), 2040, 0,     2040);
    jb.push(encodeTone(440.0, 1), 2020, 65535, 2045);
    jb.push(encodeTone(440.0, 3), 2060, 1,     2060);

    const qint64 expected[4] = {2000, 2020, 2040, 2060};
    for (int i = 0; i < 4; ++i) {
        TEST_CHECK(jb.pop().size() == FRAME_BYTES);
        TEST_CHECK(jb.getPlaybackMs() == expected[i]);
    }

    // 跨过 0 后迟到的 65535 必须丢弃
    jb.push(encodeTone(440.0, 9), 2020, 65535, 2080);
    jb.push(encodeTone(440.0, 4), 2080, 2,     2080);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);
    TEST_CHECK(jb.getPlaybackMs() == 2080);
}

static void testPlcMuteResetAndBurstRecovery()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));

    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES; ++i) {
        const qint64 ts = 3000 + i * FRAME_MS;
        jb.push(encodeTone(500.0, i), ts, static_cast<uint16_t>(10 + i), ts);
    }
    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES; ++i) {
        TEST_CHECK(jb.pop().size() == FRAME_BYTES);
        TEST_CHECK(jb.getPlaybackMs() == 3000 + i * FRAME_MS);
    }

    // 对方闭麦：前 MAX_PLC_FRAMES（3）拍走 Opus PLC 且 playbackMs 不提前清零
    for (int i = 0; i < AudioJitterBuffer::MAX_PLC_FRAMES; ++i) {
        const QByteArray plc = jb.pop();
        TEST_CHECK(plc.size() == FRAME_BYTES);
        TEST_CHECK(jb.getPlaybackMs() == 3040);
        if (i == 0) TEST_CHECK(pcmRms(plc) > PLC_MIN_RMS);
    }
    // 第 4 拍停播并清零 playbackMs
    TEST_CHECK(jb.pop().isEmpty());
    TEST_CHECK(jb.getPlaybackMs() == 0);

    // 闭麦重开麦从 500 恢复
    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES - 1; ++i) {
        const qint64 ts = 9000 + i * FRAME_MS;
        jb.push(encodeTone(500.0, 10 + i), ts, static_cast<uint16_t>(500 + i), ts);
        TEST_CHECK(jb.pop().isEmpty());
    }
    jb.push(encodeTone(500.0, 12), 9040, 502, 9040);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);
    TEST_CHECK(jb.getPlaybackMs() == 9000);

    // 突发 4 帧断档但后续 3 帧（507..509）已在池中：第 4 次缺包停播保留后续包，下一拍立即恢复
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);  // 501
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);  // 502
    jb.push(encodeTone(500.0, 20), 9140, 507, 9140);
    jb.push(encodeTone(500.0, 21), 9160, 508, 9160);
    jb.push(encodeTone(500.0, 22), 9180, 509, 9180);
    for (int i = 0; i < AudioJitterBuffer::MAX_PLC_FRAMES; ++i) {
        TEST_CHECK(jb.pop().size() == FRAME_BYTES);  // 503, 504, 505 PLC
    }
    TEST_CHECK(jb.pop().isEmpty());              // 506 触发退回预缓冲（保留 507..509）
    TEST_CHECK(jb.getPlaybackMs() == 0);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);  // 下一拍立刻以 507 恢复
    TEST_CHECK(jb.getPlaybackMs() == 9140);
}

static void testSinglePacketLoss()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));

    jb.push(encodeTone(600.0, 0), 4000, 20, 4000);
    jb.push(encodeTone(600.0, 1), 4020, 21, 4020);
    jb.push(encodeTone(600.0, 2), 4040, 22, 4040);
    jb.push(encodeTone(600.0, 4), 4080, 24, 4080);  // 缺 23

    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 4000);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 4020);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 4040);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 4040);  // 23 PLC
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 4080);  // 24 续播
    TEST_CHECK(jb.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES + 1);
}

static void testLargeSeqJumpBoundaries()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));

    jb.push(encodeTone(440.0, 0), 5000, 300, 5000);
    jb.push(encodeTone(440.0, 1), 5020, 301, 5020);
    jb.push(encodeTone(440.0, 2), 5040, 302, 5040);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 5000);  // playbackSeq -> 301

    // 精确边界：+100 不重置，+101 触发正向大跳变重置
    jb.push(encodeTone(440.0, 3), 5500,
            static_cast<uint16_t>(301 + AudioJitterBuffer::SEQ_RESET_LIMIT), 5500);
    TEST_CHECK(jb.getPlaybackMs() == 5000);

    const uint16_t forwardJumpSeq = static_cast<uint16_t>(301 + AudioJitterBuffer::SEQ_RESET_LIMIT + 1);
    jb.push(encodeTone(440.0, 4), 6000, forwardJumpSeq, 6000);
    TEST_CHECK(jb.getPlaybackMs() == 0);
    TEST_CHECK(jb.pop().isEmpty());
    jb.push(encodeTone(440.0, 5), 6020, static_cast<uint16_t>(forwardJumpSeq + 1), 6020);
    jb.push(encodeTone(440.0, 6), 6040, static_cast<uint16_t>(forwardJumpSeq + 2), 6040);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 6000);

    // 负向大跳变（对方重连序号归零 0）→ 触发重置
    jb.push(encodeTone(440.0, 7), 7000, 0, 7000);
    TEST_CHECK(jb.getPlaybackMs() == 0 && jb.pop().isEmpty());
    jb.push(encodeTone(440.0, 8), 7020, 1, 7020);
    jb.push(encodeTone(440.0, 9), 7040, 2, 7040);
    TEST_CHECK(jb.pop().size() == FRAME_BYTES && jb.getPlaybackMs() == 7000);
}

static void testDropOldPacketBeforeAndAfterReady()
{
    // 1. 起播前突发涌入 MAX_BUFFER_FRAMES + 5 帧 → 丢最老 5 帧，从第 5 帧起播
    AudioJitterBuffer jb1;
    TEST_CHECK(jb1.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    const int burstCount = AudioJitterBuffer::MAX_BUFFER_FRAMES + 5;
    for (int i = 0; i < burstCount; ++i) {
        const qint64 ts = 1000 + i * FRAME_MS;
        jb1.push(encodeTone(440.0, i), ts, static_cast<uint16_t>(i), ts);
    }
    TEST_CHECK(jb1.pop().size() == FRAME_BYTES);
    TEST_CHECK(jb1.getPlaybackMs() == 1000 + 5 * FRAME_MS);

    // 2. 已起播态突发涌入 20 帧 → m_playbackSeq 快进到新队首而不走 PLC
    AudioJitterBuffer jb2;
    TEST_CHECK(jb2.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES; ++i) {
        const qint64 ts = 2000 + i * FRAME_MS;
        jb2.push(encodeTone(440.0, i), ts, static_cast<uint16_t>(i), ts);
    }
    TEST_CHECK(jb2.pop().size() == FRAME_BYTES && jb2.getPlaybackMs() == 2000);  // seq 0 播完，当前 playbackSeq = 1
    for (int i = AudioJitterBuffer::DEFAULT_TARGET_FRAMES; i < burstCount + 1; ++i) {
        const qint64 ts = 2000 + i * FRAME_MS;
        jb2.push(encodeTone(440.0, i), ts, static_cast<uint16_t>(i), ts);
    }
    // 池中剩余最新 MAX_BUFFER_FRAMES(15) 帧：seq 6..20，下一次 pop 直接快进播 seq 6（2120ms）
    TEST_CHECK(jb2.pop().size() == FRAME_BYTES);
    TEST_CHECK(jb2.getPlaybackMs() == 2000 + 6 * FRAME_MS);
}

static void testAdaptiveTargetUpOnJitterAndEvents()
{
    // 1. 模拟持续 Wi-Fi 堵车抖动（奇数包堵 180ms、偶数包紧随 0ms 吐出，arrivalMs 严格单调递增）
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    TEST_CHECK(jb.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES);

    qint64 arrivalMs = 1000;
    for (int i = 0; i < 60; ++i) {
        const qint64 captureMs = 1000 + i * FRAME_MS;
        if (i > 0) {
            arrivalMs += (i % 2 == 1) ? 180 : 0;
        }
        jb.push(encodeTone(440.0, i), captureMs, static_cast<uint16_t>(i), arrivalMs);
    }
    // 未发生断流即提前抬升，并受 MAX_TARGET_FRAMES 封顶
    TEST_CHECK(jb.getTargetFrames() == AudioJitterBuffer::MAX_TARGET_FRAMES);

    // 2. 迟到包立即调高 1 帧目标
    AudioJitterBuffer jbLate;
    TEST_CHECK(jbLate.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES; ++i) {
        const qint64 ts = 2000 + i * FRAME_MS;
        jbLate.push(encodeTone(440.0, i), ts, static_cast<uint16_t>(10 + i), ts);
    }
    TEST_CHECK(jbLate.pop().size() == FRAME_BYTES);  // 播完 seq 10
    TEST_CHECK(jbLate.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES);
    jbLate.push(encodeTone(440.0, 0), 2000, 10, 2060);  // 迟到包 seq 10
    TEST_CHECK(jbLate.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES + 1);

    // 3. 闭麦停顿超过 1 秒重开（含到达偏差）与对端时钟回跳，不误判为抖动
    AudioJitterBuffer jbPause;
    TEST_CHECK(jbPause.init(SAMPLE_RATE, SAMPLES, CHANNELS));
    for (int i = 0; i < 3; ++i) {
        const qint64 ts = 10000 + i * FRAME_MS;
        jbPause.push(encodeTone(440.0, i), ts, static_cast<uint16_t>(i), ts);
    }
    // 模拟 5 秒闭麦停顿（偏差 260ms）
    jbPause.push(encodeTone(440.0, 3), 15060, 3, 15320);
    jbPause.push(encodeTone(440.0, 4), 15080, 4, 15340);
    TEST_CHECK(jbPause.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES);
    // 模拟对端系统时钟回跳 5 秒后按 20ms 平稳发送
    jbPause.push(encodeTone(440.0, 5), 10000, 5, 15360);
    jbPause.push(encodeTone(440.0, 6), 10020, 6, 15380);
    TEST_CHECK(jbPause.getTargetFrames() == AudioJitterBuffer::DEFAULT_TARGET_FRAMES);
}

static void testAdaptiveTargetDownAndCatchUp()
{
    AudioJitterBuffer jb;
    TEST_CHECK(jb.init(SAMPLE_RATE, SAMPLES, CHANNELS));

    // 起播并推入 9 帧制造高积压，再用 3 个迟到包把目标水位抬到 6 帧
    int seq = 0;
    for (int i = 0; i < AudioJitterBuffer::DEFAULT_TARGET_FRAMES; ++i) {
        const qint64 ts = 1000 + seq * FRAME_MS;
        jb.push(encodeTone(440.0, seq), ts, static_cast<uint16_t>(seq), ts);
        ++seq;
    }
    TEST_CHECK(jb.pop().size() == FRAME_BYTES);  // 播完 seq 0，已起播

    for (int i = 0; i < 3; ++i) {
        jb.push(encodeTone(440.0, 0), 1000, 0, 1060 + i * FRAME_MS);
    }
    TEST_CHECK(jb.getTargetFrames() == 6);

    // 额外塞入 6 帧，使池内积压达到 8 帧（160ms）
    for (int i = 0; i < 6; ++i) {
        const qint64 ts = 1000 + seq * FRAME_MS;
        jb.push(encodeTone(440.0, seq), ts, static_cast<uint16_t>(seq), ts);
        ++seq;
    }

    // 1. 连续稳播满 1 个 STABLE_FRAME_COUNT（100 帧）：目标每次只缓降 1 帧（6 -> 5）
    qint64 lastCaptureMs = 0;
    for (int i = 0; i < AudioJitterBuffer::STABLE_FRAME_COUNT; ++i) {
        lastCaptureMs = 1000 + seq * FRAME_MS;
        jb.push(encodeTone(440.0, seq), lastCaptureMs, static_cast<uint16_t>(seq), lastCaptureMs);
        ++seq;
        TEST_CHECK(jb.pop().size() == FRAME_BYTES);
    }
    TEST_CHECK(jb.getTargetFrames() == 5);

    // 2. 继续稳播 4 个周期：逐步回落并稳停在 MIN_TARGET_FRAMES（2 帧），绝不低于下限
    for (int cycle = 0; cycle < 4; ++cycle) {
        for (int i = 0; i < AudioJitterBuffer::STABLE_FRAME_COUNT; ++i) {
            lastCaptureMs = 1000 + seq * FRAME_MS;
            jb.push(encodeTone(440.0, seq), lastCaptureMs, static_cast<uint16_t>(seq), lastCaptureMs);
            ++seq;
            TEST_CHECK(jb.pop().size() == FRAME_BYTES);
        }
    }
    TEST_CHECK(jb.getTargetFrames() == AudioJitterBuffer::MIN_TARGET_FRAMES);
    // 原有 160ms 积压延迟已逐步消化回低水位（<= 目标 + 2 帧）
    TEST_CHECK(lastCaptureMs - jb.getPlaybackMs()
               <= (AudioJitterBuffer::MIN_TARGET_FRAMES + 2) * FRAME_MS);
}

int main()
{
    int err = 0;
    g_encoder = opus_encoder_create(SAMPLE_RATE, CHANNELS, OPUS_APPLICATION_VOIP, &err);
    if (!g_encoder || err != OPUS_OK) {
        std::fprintf(stderr, "opus_encoder_create failed: %d\n", err);
        return 1;
    }

    TEST_RUN(testDecoderAndInitValidation);
    TEST_RUN(testPrebufferReorderAndDuplicate);
    TEST_RUN(testSeqWrapAround);
    TEST_RUN(testPlcMuteResetAndBurstRecovery);
    TEST_RUN(testSinglePacketLoss);
    TEST_RUN(testLargeSeqJumpBoundaries);
    TEST_RUN(testDropOldPacketBeforeAndAfterReady);
    TEST_RUN(testAdaptiveTargetUpOnJitterAndEvents);
    TEST_RUN(testAdaptiveTargetDownAndCatchUp);

    opus_encoder_destroy(g_encoder);
    TEST_SUMMARY("audio_jitter_buffer");
}
