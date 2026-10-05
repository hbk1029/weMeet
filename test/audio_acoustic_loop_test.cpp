#include "../audio/audio_dsp.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QTextStream>

#define SDL_MAIN_HANDLED
extern "C" {
#include <SDL.h>
}

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#ifdef Q_OS_WIN
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <windows.h>
#endif

namespace {

constexpr int kSampleRate = 48000;
constexpr int kFrameSamples = 960;
constexpr int kFrameBytes = kFrameSamples * static_cast<int>(sizeof(spx_int16_t));
constexpr int kDurationSeconds = 8;
constexpr int kProbeStartSeconds = 1;
constexpr int kProbeEndSeconds = 7;
constexpr double kProbePeak = 11000.0; // speech-like RMS is about -19 dBFS

#ifdef Q_OS_WIN
// MinGW 8.1's endpointvolume.h only forward-declares this interface. Keep the
// official COM ABI locally so the test can read the endpoint's peak meter.
struct AudioMeterInterface;
struct AudioMeterVTable
{
    HRESULT (STDMETHODCALLTYPE* QueryInterface)(
        AudioMeterInterface*, REFIID, void**);
    ULONG (STDMETHODCALLTYPE* AddRef)(AudioMeterInterface*);
    ULONG (STDMETHODCALLTYPE* Release)(AudioMeterInterface*);
    HRESULT (STDMETHODCALLTYPE* GetPeakValue)(AudioMeterInterface*, float*);
    HRESULT (STDMETHODCALLTYPE* GetMeteringChannelCount)(AudioMeterInterface*, UINT*);
    HRESULT (STDMETHODCALLTYPE* GetChannelsPeakValues)(
        AudioMeterInterface*, UINT, float*);
    HRESULT (STDMETHODCALLTYPE* QueryHardwareSupport)(AudioMeterInterface*, DWORD*);
};
struct AudioMeterInterface
{
    const AudioMeterVTable* vtable;
};

const GUID kAudioMeterInterfaceId = {
    0xc02216f6, 0x8c67, 0x4b5b,
    {0x9d, 0x00, 0xd0, 0x08, 0xe7, 0x3e, 0x00, 0x64}
};
#endif

struct LoopContext
{
    AudioDsp* dsp = nullptr;
    std::vector<spx_int16_t> reference;
    std::vector<spx_int16_t> rawCapture;
    std::vector<spx_int16_t> processedCapture;
    std::atomic<std::size_t> playbackPosition{0};
    std::atomic<int> callbackSizeErrors{0};
};

spx_int16_t clampSample(double value)
{
    value = std::max(-32768.0, std::min(32767.0, value));
    return static_cast<spx_int16_t>(std::lround(value));
}

std::vector<spx_int16_t> makeProbe()
{
    const std::size_t total = static_cast<std::size_t>(kDurationSeconds) * kSampleRate;
    std::vector<spx_int16_t> signal(total, 0);
    std::uint32_t state = 0x7a31c9e5U;
    double phase0 = 0.0;
    double phase1 = 0.0;
    double phase2 = 0.0;
    double frequency0 = 210.0;
    double frequency1 = 880.0;
    double frequency2 = 2100.0;
    const std::size_t begin = static_cast<std::size_t>(kProbeStartSeconds) * kSampleRate;
    const std::size_t end = static_cast<std::size_t>(kProbeEndSeconds) * kSampleRate;
    for (std::size_t index = begin; index < end; ++index) {
        const std::size_t activeIndex = index - begin;
        // Change three formant-like frequencies once per 20 ms frame. Continuous
        // phases avoid clicks, while the deterministic pattern stays unique
        // enough for delay correlation and survives voice/noise processing much
        // better than low-level stationary noise.
        if ((activeIndex % kFrameSamples) == 0) {
            state = state * 1664525U + 1013904223U;
            frequency0 = 150.0 + static_cast<double>(state & 0x7fU);
            state = state * 1664525U + 1013904223U;
            frequency1 = 650.0 + static_cast<double>(state & 0x1ffU);
            state = state * 1664525U + 1013904223U;
            frequency2 = 1550.0 + static_cast<double>(state & 0x3ffU);
        }
        phase0 += 2.0 * M_PI * frequency0 / kSampleRate;
        phase1 += 2.0 * M_PI * frequency1 / kSampleRate;
        phase2 += 2.0 * M_PI * frequency2 / kSampleRate;
        if (phase0 > 2.0 * M_PI) phase0 -= 2.0 * M_PI;
        if (phase1 > 2.0 * M_PI) phase1 -= 2.0 * M_PI;
        if (phase2 > 2.0 * M_PI) phase2 -= 2.0 * M_PI;
        const double seconds = static_cast<double>(activeIndex) / kSampleRate;
        const double syllable = 0.35 + 0.65 * (0.5 + 0.5 * std::sin(
            2.0 * M_PI * (3.7 * seconds + 0.08 * std::sin(2.0 * M_PI * 0.61 * seconds))));
        const double voiced = 0.58 * std::sin(phase0)
                            + 0.27 * std::sin(phase1)
                            + 0.15 * std::sin(phase2);
        const double fadeSeconds = 0.08;
        const std::size_t fadeSamples = static_cast<std::size_t>(fadeSeconds * kSampleRate);
        double envelope = 1.0;
        if (index - begin < fadeSamples)
            envelope = static_cast<double>(index - begin) / fadeSamples;
        else if (end - index < fadeSamples)
            envelope = static_cast<double>(end - index) / fadeSamples;
        signal[index] = clampSample(voiced * syllable * kProbePeak * envelope);
    }
    return signal;
}

std::vector<spx_int16_t> makeCalibrationCue()
{
    const int cueSeconds = 3;
    std::vector<spx_int16_t> signal(
        static_cast<std::size_t>(cueSeconds) * kSampleRate, 0);
    for (int beep = 0; beep < cueSeconds; ++beep) {
        const int start = beep * kSampleRate + kSampleRate / 10;
        const int length = kSampleRate / 5;
        const double frequency = 660.0 + beep * 110.0;
        for (int offset = 0; offset < length; ++offset) {
            const double ramp = std::min(1.0,
                std::min(static_cast<double>(offset) / 480.0,
                         static_cast<double>(length - offset) / 480.0));
            signal[static_cast<std::size_t>(start + offset)] = clampSample(
                std::sin(2.0 * M_PI * frequency * offset / kSampleRate)
                * 12000.0 * ramp);
        }
    }
    return signal;
}

void SDLCALL playbackCallback(void* userdata, Uint8* stream, int len)
{
    auto* context = static_cast<LoopContext*>(userdata);
    std::memset(stream, 0, static_cast<std::size_t>(len));
    if (len <= 0 || len % kFrameBytes != 0) {
        context->callbackSizeErrors.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    auto* output = reinterpret_cast<spx_int16_t*>(stream);
    const int frameCount = len / kFrameBytes;
    for (int frame = 0; frame < frameCount; ++frame) {
        const std::size_t position = context->playbackPosition.fetch_add(
            kFrameSamples, std::memory_order_relaxed);
        spx_int16_t* destination = output + frame * kFrameSamples;
        const std::size_t available = position < context->reference.size()
            ? std::min<std::size_t>(kFrameSamples, context->reference.size() - position)
            : 0;
        if (available > 0) {
            std::copy_n(context->reference.data() + position, available, destination);
        }
        if (context->dsp) context->dsp->pushPlayback(destination);
    }
}

void SDLCALL captureCallback(void* userdata, Uint8* stream, int len)
{
    auto* context = static_cast<LoopContext*>(userdata);
    if (len <= 0 || len % kFrameBytes != 0) {
        context->callbackSizeErrors.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const auto* input = reinterpret_cast<const spx_int16_t*>(stream);
    const int frameCount = len / kFrameBytes;
    for (int frame = 0; frame < frameCount; ++frame) {
        const spx_int16_t* source = input + frame * kFrameSamples;
        context->rawCapture.insert(
            context->rawCapture.end(), source, source + kFrameSamples);
        std::vector<spx_int16_t> processed(source, source + kFrameSamples);
        if (context->dsp) context->dsp->processCapture(processed.data());
        context->processedCapture.insert(
            context->processedCapture.end(), processed.begin(), processed.end());
    }
}

bool writeMonoWave(const QString& path, const std::vector<spx_int16_t>& samples)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    const quint32 dataBytes = static_cast<quint32>(samples.size() * sizeof(spx_int16_t));
    out.writeRawData("RIFF", 4);
    out << quint32(36 + dataBytes);
    out.writeRawData("WAVE", 4);
    out.writeRawData("fmt ", 4);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(kSampleRate)
        << quint32(kSampleRate * sizeof(spx_int16_t))
        << quint16(sizeof(spx_int16_t)) << quint16(16);
    out.writeRawData("data", 4);
    out << dataBytes;
    if (!samples.empty()) {
        out.writeRawData(reinterpret_cast<const char*>(samples.data()),
                         static_cast<int>(dataBytes));
    }
    return out.status() == QDataStream::Ok;
}

QString deviceNameAt(bool capture, int index)
{
    const int count = SDL_GetNumAudioDevices(capture ? 1 : 0);
    if (index < 0 || index >= count) return QStringLiteral("default");
    const char* name = SDL_GetAudioDeviceName(index, capture ? 1 : 0);
    return name ? QString::fromUtf8(name) : QStringLiteral("default");
}

void printDevices(QTextStream& out)
{
    for (int capture = 0; capture <= 1; ++capture) {
        const int count = SDL_GetNumAudioDevices(capture);
        out << (capture ? "CAPTURE_DEVICE_COUNT=" : "PLAYBACK_DEVICE_COUNT=")
            << count << '\n';
        for (int index = 0; index < count; ++index) {
            out << (capture ? "CAPTURE_DEVICE[" : "PLAYBACK_DEVICE[")
                << index << "]=" << deviceNameAt(capture != 0, index) << '\n';
        }
    }
    out.flush();
}

void printDefaultEndpoint(QTextStream& out, bool capture)
{
#ifdef Q_OS_WIN
    const QString endpoint = capture
        ? QStringLiteral("CAPTURE") : QStringLiteral("PLAYBACK");
    const HRESULT initializeResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ownsCom = SUCCEEDED(initializeResult);
    const bool comReady = ownsCom || initializeResult == RPC_E_CHANGED_MODE;
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioEndpointVolume* volume = nullptr;
    HRESULT result = comReady
        ? CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           __uuidof(IMMDeviceEnumerator),
                           reinterpret_cast<void**>(&enumerator))
        : initializeResult;
    if (SUCCEEDED(result))
        result = enumerator->GetDefaultAudioEndpoint(
            capture ? eCapture : eRender, eConsole, &device);

    DWORD deviceState = 0;
    HRESULT stateResult = E_FAIL;
    if (SUCCEEDED(result)) {
        stateResult = device->GetState(&deviceState);
        result = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                  nullptr, reinterpret_cast<void**>(&volume));
    }

    BOOL muted = FALSE;
    float scalar = -1.0f;
    const HRESULT muteResult = SUCCEEDED(result) ? volume->GetMute(&muted) : result;
    const HRESULT scalarResult = SUCCEEDED(result)
        ? volume->GetMasterVolumeLevelScalar(&scalar) : result;
    out << "COREAUDIO_" << endpoint << "_QUERY="
        << (SUCCEEDED(stateResult) && SUCCEEDED(muteResult) && SUCCEEDED(scalarResult)
            ? "PASS" : "FAIL") << '\n';
    if (FAILED(stateResult) || FAILED(muteResult) || FAILED(scalarResult)) {
        out << "COREAUDIO_" << endpoint << "_HRESULT="
            << QStringLiteral("0x%1").arg(static_cast<quint32>(result), 8, 16,
                                           QLatin1Char('0')) << '\n';
    }
    if (SUCCEEDED(stateResult))
        out << "COREAUDIO_" << endpoint << "_STATE=" << deviceState << '\n';
    if (SUCCEEDED(muteResult))
        out << "COREAUDIO_" << endpoint << "_MUTED=" << (muted ? 1 : 0) << '\n';
    if (SUCCEEDED(scalarResult))
        out << "COREAUDIO_" << endpoint << "_VOLUME_PERCENT="
            << QString::number(static_cast<double>(scalar) * 100.0, 'f', 1) << '\n';
    if (volume) volume->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (ownsCom) CoUninitialize();
#else
    Q_UNUSED(capture);
    out << "COREAUDIO_ENDPOINT_QUERY=NOT_SUPPORTED\n";
#endif
    out.flush();
}

double readDefaultRenderPeak()
{
#ifdef Q_OS_WIN
    const HRESULT initializeResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ownsCom = SUCCEEDED(initializeResult);
    const bool comReady = ownsCom || initializeResult == RPC_E_CHANGED_MODE;
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    AudioMeterInterface* meter = nullptr;
    HRESULT result = comReady
        ? CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           __uuidof(IMMDeviceEnumerator),
                           reinterpret_cast<void**>(&enumerator))
        : initializeResult;
    if (SUCCEEDED(result))
        result = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (SUCCEEDED(result))
        result = device->Activate(kAudioMeterInterfaceId, CLSCTX_ALL,
                                  nullptr, reinterpret_cast<void**>(&meter));
    float peak = -1.0f;
    if (SUCCEEDED(result)) result = meter->vtable->GetPeakValue(meter, &peak);
    if (meter) meter->vtable->Release(meter);
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (ownsCom) CoUninitialize();
    return SUCCEEDED(result) ? static_cast<double>(peak) : -1.0;
#else
    return -1.0;
#endif
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    QTextStream out(stdout);
    QTextStream err(stderr);
    out.setCodec("UTF-8");
    err.setCodec("UTF-8");
    QString outputDir;
    int playbackDeviceIndex = -1;
    int captureDeviceIndex = -1;
    bool listDevicesOnly = false;
    bool captureOnly = false;
    const QStringList arguments = application.arguments();
    for (int index = 1; index < arguments.size(); ++index) {
        if (arguments[index] == QStringLiteral("--output-dir")) {
            if (index + 1 >= arguments.size()) break;
            outputDir = arguments[index + 1];
            ++index;
        } else if (arguments[index] == QStringLiteral("--playback-device-index")) {
            if (index + 1 >= arguments.size()) break;
            playbackDeviceIndex = arguments[index + 1].toInt();
            ++index;
        } else if (arguments[index] == QStringLiteral("--capture-device-index")) {
            if (index + 1 >= arguments.size()) break;
            captureDeviceIndex = arguments[index + 1].toInt();
            ++index;
        } else if (arguments[index] == QStringLiteral("--list-devices")) {
            listDevicesOnly = true;
        } else if (arguments[index] == QStringLiteral("--capture-only")) {
            captureOnly = true;
        }
    }

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        err << "ACOUSTIC_CAPTURE=FAIL reason=sdl_init error=" << SDL_GetError() << '\n';
        return 1;
    }
    printDevices(out);
    printDefaultEndpoint(out, false);
    printDefaultEndpoint(out, true);
    if (listDevicesOnly) {
        SDL_Quit();
        return 0;
    }
    if (outputDir.isEmpty() || !QDir().mkpath(outputDir)) {
        err << "ACOUSTIC_CAPTURE=FAIL reason=invalid_output_dir\n";
        SDL_Quit();
        return 1;
    }

    QByteArray playbackDeviceName;
    QByteArray captureDeviceName;
    const char* playbackDeviceArgument = nullptr;
    const char* captureDeviceArgument = nullptr;
    if (playbackDeviceIndex >= 0) {
        playbackDeviceName = deviceNameAt(false, playbackDeviceIndex).toUtf8();
        playbackDeviceArgument = playbackDeviceName.constData();
    }
    if (captureDeviceIndex >= 0) {
        captureDeviceName = deviceNameAt(true, captureDeviceIndex).toUtf8();
        captureDeviceArgument = captureDeviceName.constData();
    }

    AudioDsp dsp;
    if (!dsp.init(kSampleRate, kFrameSamples)) {
        err << "ACOUSTIC_CAPTURE=FAIL reason=dsp_init\n";
        SDL_Quit();
        return 1;
    }

    LoopContext context;
    context.dsp = &dsp;
    context.reference = captureOnly ? makeCalibrationCue() : makeProbe();
    const std::size_t reserveSamples =
        static_cast<std::size_t>(kDurationSeconds + 2) * kSampleRate;
    context.rawCapture.reserve(reserveSamples);
    context.processedCapture.reserve(reserveSamples);

    SDL_AudioSpec playbackDesired{};
    playbackDesired.freq = kSampleRate;
    playbackDesired.format = AUDIO_S16LSB;
    playbackDesired.channels = 1;
    playbackDesired.samples = kFrameSamples;
    playbackDesired.callback = playbackCallback;
    playbackDesired.userdata = &context;
    SDL_AudioSpec playbackObtained{};
    const SDL_AudioDeviceID playbackDevice = SDL_OpenAudioDevice(
        playbackDeviceArgument, 0, &playbackDesired, &playbackObtained, 0);

    SDL_AudioSpec captureDesired{};
    captureDesired.freq = kSampleRate;
    captureDesired.format = AUDIO_S16LSB;
    captureDesired.channels = 1;
    captureDesired.samples = kFrameSamples;
    captureDesired.callback = captureCallback;
    captureDesired.userdata = &context;
    SDL_AudioSpec captureObtained{};
    const SDL_AudioDeviceID captureDevice = SDL_OpenAudioDevice(
        captureDeviceArgument, 1, &captureDesired, &captureObtained, 0);

    const bool exactPlayback = playbackDevice != 0
        && playbackObtained.freq == kSampleRate
        && playbackObtained.format == AUDIO_S16LSB
        && playbackObtained.channels == 1;
    const bool exactCapture = captureDevice != 0
        && captureObtained.freq == kSampleRate
        && captureObtained.format == AUDIO_S16LSB
        && captureObtained.channels == 1;
    if (!exactPlayback || !exactCapture) {
        err << "ACOUSTIC_CAPTURE=FAIL reason=device_open_or_format"
            << " playback=" << playbackDevice << " capture=" << captureDevice
            << " error=" << SDL_GetError() << '\n';
        if (playbackDevice) SDL_CloseAudioDevice(playbackDevice);
        if (captureDevice) SDL_CloseAudioDevice(captureDevice);
        dsp.destroy();
        SDL_Quit();
        return 1;
    }

    out << "PLAYBACK_DEVICE="
        << (playbackDeviceIndex >= 0 ? deviceNameAt(false, playbackDeviceIndex)
                                     : QStringLiteral("system-default")) << '\n';
    out << "CAPTURE_DEVICE="
        << (captureDeviceIndex >= 0 ? deviceNameAt(true, captureDeviceIndex)
                                    : QStringLiteral("system-default")) << '\n';
    if (captureOnly) {
        out << "INPUT_CALIBRATION_NOTICE=speak_for_8_seconds_after_three_beeps\n";
    } else {
        out << "ACOUSTIC_NOTICE=playing_moderate_speech_like_probe_for_6_seconds\n";
    }
    out.flush();

    if (captureOnly) {
        SDL_PauseAudioDevice(playbackDevice, 0);
        SDL_Delay(1500);
        const double cueRenderPeak = readDefaultRenderPeak();
        out << "COREAUDIO_PLAYBACK_METER_PEAK_PERCENT="
            << (cueRenderPeak >= 0.0
                ? QString::number(cueRenderPeak * 100.0, 'f', 2)
                : QStringLiteral("unavailable")) << '\n';
        out.flush();
        SDL_Delay(1500);
        SDL_PauseAudioDevice(playbackDevice, 1);
        SDL_LockAudioDevice(playbackDevice);
        context.reference.assign(
            static_cast<std::size_t>(kDurationSeconds) * kSampleRate, 0);
        context.playbackPosition.store(0, std::memory_order_relaxed);
        SDL_UnlockAudioDevice(playbackDevice);
    }
    SDL_PauseAudioDevice(captureDevice, 0);
    SDL_PauseAudioDevice(playbackDevice, 0);
    if (captureOnly) {
        SDL_Delay(kDurationSeconds * 1000);
    } else {
        SDL_Delay(2500);
        const double probeRenderPeak = readDefaultRenderPeak();
        out << "COREAUDIO_PLAYBACK_METER_PEAK_PERCENT="
            << (probeRenderPeak >= 0.0
                ? QString::number(probeRenderPeak * 100.0, 'f', 2)
                : QStringLiteral("unavailable")) << '\n';
        out.flush();
        SDL_Delay(kDurationSeconds * 1000 - 2500);
    }
    SDL_PauseAudioDevice(playbackDevice, 1);
    SDL_PauseAudioDevice(captureDevice, 1);
    SDL_CloseAudioDevice(playbackDevice);
    SDL_CloseAudioDevice(captureDevice);

    const QString referencePath = QDir(outputDir).filePath(QStringLiteral("reference.wav"));
    const QString rawPath = QDir(outputDir).filePath(QStringLiteral("mic_raw.wav"));
    const QString processedPath = QDir(outputDir).filePath(QStringLiteral("mic_processed.wav"));
    const bool filesWritten = writeMonoWave(referencePath, context.reference)
        && writeMonoWave(rawPath, context.rawCapture)
        && writeMonoWave(processedPath, context.processedCapture);

    out << "REFERENCE_SAMPLES=" << context.reference.size() << '\n';
    out << "CAPTURED_SAMPLES=" << context.rawCapture.size() << '\n';
    out << "CALLBACK_SIZE_ERRORS=" << context.callbackSizeErrors.load() << '\n';
    double rawMean = 0.0;
    int rawPeak = 0;
    for (const spx_int16_t sample : context.rawCapture) {
        rawMean += sample;
        rawPeak = std::max(rawPeak, std::abs(static_cast<int>(sample)));
    }
    if (!context.rawCapture.empty()) rawMean /= context.rawCapture.size();
    double rawPower = 0.0;
    for (const spx_int16_t sample : context.rawCapture) {
        const double centered = static_cast<double>(sample) - rawMean;
        rawPower += centered * centered;
    }
    const double rawRms = context.rawCapture.empty()
        ? 0.0 : std::sqrt(rawPower / context.rawCapture.size());
    out << "RAW_CAPTURE_PEAK=" << rawPeak << '\n';
    out << "RAW_CAPTURE_RMS=" << QString::number(rawRms, 'f', 2) << '\n';
    out << "ACOUSTIC_CAPTURE="
        << (filesWritten && !context.rawCapture.empty()
            && context.callbackSizeErrors.load() == 0 ? "PASS" : "FAIL") << '\n';
    out.flush();

    const bool inputCalibrationPassed = rawPeak >= 500 && rawRms >= 80.0;
    if (captureOnly) {
        out << "INPUT_CALIBRATION="
            << (inputCalibrationPassed ? "PASS" : "FAIL") << '\n';
        out.flush();
    }
    dsp.destroy();
    SDL_Quit();
    if (captureOnly) return inputCalibrationPassed ? 0 : 2;
    return filesWritten && !context.rawCapture.empty()
        && context.callbackSizeErrors.load() == 0 ? 0 : 1;
}
