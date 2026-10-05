#include "../audio/audio_dsp.h"

#include <QCoreApplication>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 960;
constexpr int kTotalFrames = 700;
constexpr int kEchoWarmupFrames = 250;
constexpr int kEchoMeasureEndFrame = 475;
constexpr int kDoubleTalkStartFrame = 475;
constexpr double kMinimumErleDb = 10.0;
constexpr double kMinimumNearCorrelation = 0.75;
constexpr double kMinimumNearGain = 0.20;
constexpr double kMaximumNearGain = 5.0;

struct Accumulator
{
    double inputPower = 0.0;
    double outputPower = 0.0;
    std::uint64_t samples = 0;
};

struct AlignmentResult
{
    double correlation = 0.0;
    double gain = 0.0;
    int lagFrames = 0;
};

spx_int16_t clampSample(double value)
{
    value = std::max(-32768.0, std::min(32767.0, value));
    return static_cast<spx_int16_t>(std::lround(value));
}

double sampleAt(const std::vector<spx_int16_t>& signal, std::int64_t index)
{
    if (index < 0 || index >= static_cast<std::int64_t>(signal.size())) {
        return 0.0;
    }
    return signal[static_cast<std::size_t>(index)];
}

AlignmentResult alignmentAtLag(const std::vector<double>& output,
                               const std::vector<double>& reference,
                               int lagFrames)
{
    double outputPower = 0.0;
    double referencePower = 0.0;
    double crossPower = 0.0;
    const int lagSamples = lagFrames * kFrameSamples;
    const int count = static_cast<int>(std::min(output.size(), reference.size()));
    for (int outputIndex = 0; outputIndex < count; ++outputIndex) {
        const int referenceIndex = outputIndex - lagSamples;
        if (referenceIndex < 0 || referenceIndex >= count) {
            continue;
        }
        const double outputSample = output[static_cast<std::size_t>(outputIndex)];
        const double referenceSample = reference[static_cast<std::size_t>(referenceIndex)];
        outputPower += outputSample * outputSample;
        referencePower += referenceSample * referenceSample;
        crossPower += outputSample * referenceSample;
    }
    AlignmentResult result;
    result.lagFrames = lagFrames;
    const double denominator = std::sqrt(outputPower * referencePower);
    result.correlation = denominator > 0.0 ? crossPower / denominator : 0.0;
    result.gain = referencePower > 0.0 ? crossPower / referencePower : 0.0;
    return result;
}

void addEchoSample(Accumulator& metrics, double input, double output)
{
    metrics.inputPower += input * input;
    metrics.outputPower += output * output;
    ++metrics.samples;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    QTextStream out(stdout);
    QTextStream err(stderr);

    AudioDsp dsp;
    if (!dsp.init(kSampleRate, kFrameSamples)) {
        err << "AEC_INIT=FAIL\n";
        return 1;
    }

    const std::size_t totalSamples = static_cast<std::size_t>(kTotalFrames) * kFrameSamples;
    std::vector<spx_int16_t> farEnd(totalSamples);
    std::uint32_t randomState = 0x51f15e5dU;
    double previousNoise = 0.0;
    for (std::size_t index = 0; index < totalSamples; ++index) {
        randomState = randomState * 1664525U + 1013904223U;
        const double white = (static_cast<int>((randomState >> 16) & 0xffffU) - 32768) * 0.22;
        // A deterministic, speech-band-like reference keeps the test repeatable
        // while exercising the same wide spectrum an AEC sees in a call.
        const double bandLimited = 0.72 * previousNoise + 0.28 * white;
        previousNoise = bandLimited;
        farEnd[index] = clampSample(bandLimited);
    }

    std::vector<spx_int16_t> nearSignal(totalSamples);
    randomState = 0xc001d00dU;
    previousNoise = 0.0;
    for (std::size_t index = 0; index < totalSamples; ++index) {
        randomState = randomState * 1103515245U + 12345U;
        const double white = (static_cast<int>((randomState >> 16) & 0xffffU) - 32768) * 0.30;
        const double bandLimited = 0.78 * previousNoise + 0.22 * white;
        previousNoise = bandLimited;
        nearSignal[index] = clampSample(bandLimited);
    }

    std::vector<spx_int16_t> playback(kFrameSamples);
    std::vector<spx_int16_t> capture(kFrameSamples);
    std::vector<double> nearEnd(kFrameSamples);
    Accumulator echoMetrics;
    std::vector<double> doubleTalkOutput;
    std::vector<double> doubleTalkReference;
    const std::int64_t soundcardDelay = 2LL * kFrameSamples;

    for (int frame = 0; frame < kTotalFrames; ++frame) {
        const std::size_t frameStart = static_cast<std::size_t>(frame) * kFrameSamples;
        std::copy_n(farEnd.begin() + static_cast<std::ptrdiff_t>(frameStart),
                    kFrameSamples,
                    playback.begin());

        const bool doubleTalk = frame >= kDoubleTalkStartFrame;
        for (int sample = 0; sample < kFrameSamples; ++sample) {
            const std::int64_t absolute = static_cast<std::int64_t>(frameStart) + sample;
            // Fixed two-frame device latency plus a short room impulse response.
            const double echo =
                0.58 * sampleAt(farEnd, absolute - soundcardDelay) +
                0.16 * sampleAt(farEnd, absolute - soundcardDelay - 47) -
                0.07 * sampleAt(farEnd, absolute - soundcardDelay - 131);
            double nearSample = 0.0;
            if (doubleTalk) {
                nearSample = nearSignal[static_cast<std::size_t>(absolute)];
            }
            nearEnd[static_cast<std::size_t>(sample)] = nearSample;
            capture[static_cast<std::size_t>(sample)] = clampSample(echo + nearSample);
        }

        dsp.pushPlayback(playback.data());

        std::vector<spx_int16_t> microphone = capture;
        dsp.processCapture(capture.data());

        if (frame >= kEchoWarmupFrames && frame < kEchoMeasureEndFrame) {
            for (int sample = 0; sample < kFrameSamples; ++sample) {
                addEchoSample(echoMetrics,
                              microphone[static_cast<std::size_t>(sample)],
                              capture[static_cast<std::size_t>(sample)]);
            }
        } else if (doubleTalk) {
            for (int sample = 0; sample < kFrameSamples; ++sample) {
                doubleTalkOutput.push_back(capture[static_cast<std::size_t>(sample)]);
                doubleTalkReference.push_back(nearEnd[static_cast<std::size_t>(sample)]);
            }
        }
    }

    const double epsilon = std::numeric_limits<double>::epsilon();
    const double erleDb = 10.0 * std::log10(
        std::max(echoMetrics.inputPower, epsilon) /
        std::max(echoMetrics.outputPower, epsilon));
    AlignmentResult bestAlignment;
    for (int lagFrames = 0; lagFrames <= 2; ++lagFrames) {
        const AlignmentResult candidate = alignmentAtLag(
            doubleTalkOutput, doubleTalkReference, lagFrames);
        if (candidate.correlation > bestAlignment.correlation) {
            bestAlignment = candidate;
        }
    }
    const double correlation = bestAlignment.correlation;
    const double nearGain = bestAlignment.gain;

    out.setRealNumberNotation(QTextStream::FixedNotation);
    out.setRealNumberPrecision(3);
    out << "AEC_ERLE_DB=" << erleDb << '\n';
    out << "DOUBLE_TALK_CORRELATION=" << correlation << '\n';
    out << "DOUBLE_TALK_NEAR_GAIN=" << nearGain << '\n';
    out << "DOUBLE_TALK_DELAY_MS="
        << (bestAlignment.lagFrames * kFrameSamples * 1000 / kSampleRate) << '\n';

    const bool erlePassed = std::isfinite(erleDb) && erleDb >= kMinimumErleDb;
    const bool doubleTalkPassed = std::isfinite(correlation) &&
        correlation >= kMinimumNearCorrelation &&
        std::isfinite(nearGain) &&
        nearGain >= kMinimumNearGain &&
        nearGain <= kMaximumNearGain;
    out << "AEC_SUPPRESSION=" << (erlePassed ? "PASS" : "FAIL") << '\n';
    out << "DOUBLE_TALK_PRESERVATION=" << (doubleTalkPassed ? "PASS" : "FAIL") << '\n';
    return erlePassed && doubleTalkPassed ? 0 : 1;
}
