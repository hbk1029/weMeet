// WeMeetAsr — ASR service, stdin PCM → stdout JSON
#include "asr_service.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static std::string jsonEscape(const std::string& s) {
    std::string out;
    size_t n = s.size();
    out.reserve(n + 16);
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"')      { out += "\\\""; }
        else if (c == '\\') { out += "\\\\"; }
        else if (c == '\n') { out += "\\n";  }
        else if (c == '\r') { out += "\\r";  }
        else if (c == '\t') { out += "\\t";  }
        else if (c < 0x20)  {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
            out += buf;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

static void writeJson(const char* type, const std::string& text, int userId) {
    std::string escaped = jsonEscape(text);
    std::string line = "{\"type\":\"";
    line += type;
    line += "\",\"text\":\"";
    line += escaped;
    line += "\",\"user\":";
    line += std::to_string(userId);
    line += "}\n";

    std::fprintf(stderr, "WRITEJSON type=%s textIn=[%s] escaped=[%s] outLen=%zu\n",
                 type, text.c_str(), escaped.c_str(), line.size());
    std::fflush(stderr);

#ifdef _WIN32
    _write(_fileno(stdout), line.data(), (unsigned int)line.size());
#else
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
#endif
}

static void writeError(const std::string& msg) {
    std::string line = "{\"type\":\"error\",\"message\":\""
                     + jsonEscape(msg) + "\"}\n";
#ifdef _WIN32
    _write(_fileno(stdout), line.data(), (unsigned int)line.size());
#else
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
#endif
}

static std::vector<float> s16ToFloat(const int16_t* src, int n) {
    std::vector<float> dst(n);
    constexpr float scale = 1.0f / 32768.0f;
    for (int i = 0; i < n; i++)
        dst[i] = static_cast<float>(src[i]) * scale;
    return dst;
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        writeError("usage: WeMeetAsr.exe <model_path>");
        return 1;
    }
    std::string modelPath = argv[1];

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    AsrConfig cfg;
    cfg.modelPath = modelPath;

    AsrCallback callback = [](const AsrResult& result) {
        std::fprintf(stderr, "CALLBACK type=%s textlen=%zu text=[%s]\n",
                     result.isFinal ? "final" : "partial",
                     result.text.size(), result.text.c_str());
        std::fflush(stderr);
        writeJson(result.isFinal ? "final" : "partial", result.text, result.userId);
    };

    AsrManager manager(cfg, std::move(callback));
    if (!manager.isReady()) {
        writeError("model init failed");
        return 1;
    }

    manager.addUser(0);
    std::fprintf(stderr, "ASR ready\n");
    std::fflush(stderr);

    constexpr int kSamplesPerChunk = 960;
    constexpr int kBytesPerChunk = kSamplesPerChunk * sizeof(int16_t);
    std::vector<int16_t> buf(kSamplesPerChunk);

    while (true) {
        std::cin.read(reinterpret_cast<char*>(buf.data()), kBytesPerChunk);
        std::streamsize bytesRead = std::cin.gcount();
        if (bytesRead == 0 && std::cin.eof()) break;
        int n = static_cast<int>(bytesRead / sizeof(int16_t));
        if (n == 0) continue;
        auto samples = s16ToFloat(buf.data(), n);
        manager.onAudioData(0, samples.data(), n);
    }

    manager.removeUser(0);
    manager.shutdown();
    return 0;
}
