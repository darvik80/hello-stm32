#include "log_stub.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "log.h"

namespace {

char      g_last[256];
int       g_count      = 0;
LogLevel  g_min_level  = LogLevel::Trace;
bool      g_color      = false;
Log::Sink g_sink       = nullptr;
LogLevel  g_sink_level = LogLevel::Info;

} // namespace

void Log::set_level(LogLevel min_level) noexcept { g_min_level = min_level; }
LogLevel Log::level() noexcept { return g_min_level; }

void Log::set_color(bool enabled) noexcept { g_color = enabled; }
bool Log::color() noexcept { return g_color; }

void Log::set_sink(Sink sink, LogLevel min_level) noexcept
{
    g_sink       = sink;
    g_sink_level = min_level;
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
    if (level < g_min_level && (!g_sink || level < g_sink_level)) return;

    char msg[192];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, args);
    va_end(args);

    const char* mod = (module && module[0]) ? module : "app";
    if (level >= g_min_level) {
        std::snprintf(g_last, sizeof g_last, "[%-5s] %s: %s", mod, level_name(level), msg);
        ++g_count;
    }
    if (g_sink && level >= g_sink_level) {
        g_sink(0, level, mod, msg);
    }
}

void Log::printf(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(g_last, sizeof g_last, fmt, args);
    va_end(args);
    ++g_count;
}

namespace log_stub {

const char* last() { return g_last; }
int count() { return g_count; }

void reset()
{
    g_last[0] = '\0';
    g_count   = 0;
}

} // namespace log_stub
