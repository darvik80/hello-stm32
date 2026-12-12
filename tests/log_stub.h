#ifndef LOG_STUB_H
#define LOG_STUB_H

//------------------------------------------------------------------------------
/**
 * @file log_stub.h
 * @brief Host replacement for the firmware console, backed by log_stub.cpp.
 *
 * targets/stm32/src/log.cpp serializes output through an RTOS mutex, which does not exist
 * on the host. The stub keeps the last line instead of printing it, so tests can
 * assert what the console would have shown.
 */

namespace log_stub {

/// @brief Most recent formatted line; empty when nothing was logged.
const char* last();

/// @brief Number of lines logged since the last reset().
int count();

/// @brief Forget the recorded line and the counter.
void reset();

} // namespace log_stub

#endif // LOG_STUB_H
