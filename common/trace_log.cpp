#include "trace_log.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <functional>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace {
std::FILE* g_logFile = nullptr;
std::mutex g_logMutex;
}  // namespace

void initTraceLog()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        return;
    }
    char path[256];
    std::snprintf(path, sizeof(path), "/tmp/wemeet_trace_%lu.log",
                  static_cast<unsigned long>(::getpid()));
    g_logFile = std::fopen(path, "wb");
    if (!g_logFile) {
        return;
    }
    std::fwrite("\xEF\xBB\xBF", 1, 3, g_logFile);
    std::fflush(g_logFile);
}

void traceLog(const char* file, int line, const char* func, const char* fmt, ...)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile) {
        return;
    }

    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmLocal{};
    localtime_r(&tt, &tmLocal);

    const unsigned long tid = static_cast<unsigned long>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()) & 0xFFFFFu);

    char buf[1024];
    int offset = std::snprintf(
        buf, sizeof(buf), "%02d:%02d:%02d.%03d [%05lu] %s:%d %s() ",
        tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec,
        static_cast<int>(ms.count()), tid, file, line, func);

    if (offset > 0 && offset < static_cast<int>(sizeof(buf)) - 2) {
        va_list args;
        va_start(args, fmt);
        int written = std::vsnprintf(buf + offset,
                                     sizeof(buf) - static_cast<size_t>(offset) - 2,
                                     fmt, args);
        va_end(args);
        if (written > 0) {
            int maxRem = static_cast<int>(sizeof(buf)) - offset - 2;
            offset += (written < maxRem) ? written : maxRem;
        }
    }

    if (offset > 0 && offset < static_cast<int>(sizeof(buf)) - 1) {
        buf[offset++] = '\n';
        buf[offset] = '\0';
        std::fwrite(buf, 1, static_cast<size_t>(offset), g_logFile);
        std::fflush(g_logFile);
    }
}
