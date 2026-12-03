#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <scmRTOS.h>

namespace {

OS::TMutex  s_mutex;
LogLevel    s_min_level  = static_cast<LogLevel>(LOG_MIN_LEVEL);
bool        s_color      = (LOG_USE_COLOR != 0);
Log::Sink   s_sink       = nullptr;
LogLevel    s_sink_level = LogLevel::Info;

constexpr size_t kMsgBufCap = 160;

const char* level_color(LogLevel lvl) noexcept
{
    switch (lvl) {
    case LogLevel::Trace: return "\x1b[90m";    // bright black (gray)
    case LogLevel::Debug: return "\x1b[36m";    // cyan
    case LogLevel::Info:  return "\x1b[32m";    // green
    case LogLevel::Warn:  return "\x1b[33m";    // yellow
    case LogLevel::Crit:  return "\x1b[1;31m";  // bold red
    default:              return "";
    }
}

void strip_crlf(char* buf) noexcept
{
    size_t n = std::strlen(buf);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n')) {
        buf[--n] = '\0';
    }
}

void emit(LogLevel level, const char* module, const char* fmt, va_list args)
{
    const bool to_console = (level >= s_min_level);
    const bool to_sink    = (s_sink != nullptr) && (level >= s_sink_level);
    if (!to_console && !to_sink) return;

    char msg[kMsgBufCap];
    std::vsnprintf(msg, sizeof msg, fmt, args);
    strip_crlf(msg);

    const uint32_t ts_ms = static_cast<uint32_t>(OS::get_tick_count());
    const char*    mod   = (module && module[0]) ? module : "app";

    if (to_console) {
        const uint32_t sec = ts_ms / 1000u;
        const uint32_t ms  = ts_ms % 1000u;
        OS::TMutexLocker lock(s_mutex);
        if (s_color) {
            std::fprintf(stdout, "\x1b[90m[%5lu.%03lu]\x1b[0m %s%-5s\x1b[0m \x1b[35m[%-5s]\x1b[0m %s\r\n",
                         static_cast<unsigned long>(sec),
                         static_cast<unsigned long>(ms),
                         level_color(level),
                         Log::level_name(level),
                         mod,
                         msg);
        } else {
            std::fprintf(stdout, "[%5lu.%03lu] %-5s [%-5s] %s\r\n",
                         static_cast<unsigned long>(sec),
                         static_cast<unsigned long>(ms),
                         Log::level_name(level),
                         mod,
                         msg);
        }
    }

    if (to_sink) {
        s_sink(ts_ms, level, mod, msg);
    }
}

} // namespace

void Log::set_level(LogLevel min_level) noexcept { s_min_level = min_level; }
LogLevel Log::level() noexcept { return s_min_level; }

void Log::set_color(bool enabled) noexcept { s_color = enabled; }
bool Log::color() noexcept { return s_color; }

void Log::set_sink(Sink sink, LogLevel min_level) noexcept
{
    s_sink       = sink;
    s_sink_level = min_level;
}

const char* Log::level_name(LogLevel level) noexcept
{
    switch (level) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info:  return "INFO";
    case LogLevel::Warn:  return "WARN";
    case LogLevel::Crit:  return "CRIT";
    default:              return "OFF";
    }
}

void Log::write(LogLevel level, const char* module, const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    emit(level, module, fmt, args);
    va_end(args);
}

void Log::printf(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    emit(LogLevel::Info, "app", fmt, args);
    va_end(args);
}
