#include "log_stub.h"

#include <cstdarg>
#include <cstdio>

#include "log.h"

namespace {

char g_last[256];
int  g_count = 0;

} // namespace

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
