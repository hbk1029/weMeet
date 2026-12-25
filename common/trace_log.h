#pragma once

// 跨平台线程安全诊断日志：写入 /tmp/wemeet_trace_<PID>.log
void initTraceLog();
void traceLog(const char* file, int line, const char* func, const char* fmt, ...);

#define TRACE(fmt, ...) traceLog(__FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
