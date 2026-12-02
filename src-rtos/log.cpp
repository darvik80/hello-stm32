#include "log.h"

#include <cstdarg>
#include <cstdio>

#include <scmRTOS.h>

namespace {
OS::TMutex s_mutex;
}

void Log::printf(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    {
        OS::TMutexLocker lock(s_mutex);
        std::vfprintf(stdout, fmt, args);
    }
    va_end(args);
}
