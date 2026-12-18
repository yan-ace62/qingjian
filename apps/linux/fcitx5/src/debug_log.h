//! 诊断日志：只有设了 QINGJIAN_DEBUG=1 才写文件，默认零输出、不建文件。
//! 路径优先取 QINGJIAN_DEBUG_LOG，否则 ~/.cache/qingjian-addon.log。
#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace qingjian {

inline bool debugOn() {
    static const bool on = std::getenv("QINGJIAN_DEBUG") != nullptr;
    return on;
}

inline const char *debugPath() {
    static const std::string path = [] {
        if (const char *p = std::getenv("QINGJIAN_DEBUG_LOG")) return std::string(p);
        if (const char *home = std::getenv("HOME")) return std::string(home) + "/.cache/qingjian-addon.log";
        return std::string("/tmp/qingjian-addon.log");
    }();
    return path.c_str();
}

inline void logf(const char *fmt, ...) {
    if (!debugOn()) return;
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    tm local{};
    localtime_r(&ts.tv_sec, &local);
    FILE *file = std::fopen(debugPath(), "a");
    if (!file) return;
    std::fprintf(file, "%02d:%02d:%02d.%03ld ", local.tm_hour, local.tm_min, local.tm_sec,
                 ts.tv_nsec / 1000000);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(file, fmt, args);
    va_end(args);
    std::fputc('\n', file);
    std::fclose(file);
}

} // namespace qingjian