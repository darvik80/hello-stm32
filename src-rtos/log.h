#ifndef LOG_H
#define LOG_H

#include <cstdint>

/**
 * @brief Log severity levels, ordered from most verbose to most severe.
 */
enum class LogLevel : uint8_t {
    Trace = 0,
    Debug = 1,
    Info  = 2,
    Warn  = 3,
    Crit  = 4,
    Off   = 5,
};

#ifndef LOG_USE_COLOR
#define LOG_USE_COLOR 1
#endif

#ifndef LOG_MIN_LEVEL
#define LOG_MIN_LEVEL 0   // Trace
#endif

/**
 * @brief Structured, thread-safe logger with levels, module tags, optional ANSI
 *        color, and a pluggable sink (e.g. for forwarding logs to Cogitor IoT).
 *
 * Output format on console:
 *   [  12.345] INFO  [iot  ] connected
 */
class Log {
public:
    /** @brief Optional secondary sink called for each emitted log message. */
    using Sink = void (*)(uint32_t ts_ms, LogLevel level,
                          const char* module, const char* message);

    static void set_level(LogLevel min_level) noexcept;
    static LogLevel level() noexcept;

    static void set_color(bool enabled) noexcept;
    static bool color() noexcept;

    /** @brief Attach (or clear with nullptr) a secondary log sink. */
    static void set_sink(Sink sink, LogLevel min_level = LogLevel::Info) noexcept;

    /** @brief Upper-case level name ("TRACE", "DEBUG", "INFO", "WARN", "CRIT"). */
    static const char* level_name(LogLevel level) noexcept;

    /**
     * @brief Format and emit one structured log line.
     *
     * Trailing CR/LF in @p fmt are not required (and are stripped if present).
     */
    static void write(LogLevel level, const char* module, const char* fmt, ...)
        __attribute__((format(printf, 3, 4)));

    /**
     * @brief Legacy unstructured printf (routed to Info / "app").
     */
    static void printf(const char* fmt, ...)
        __attribute__((format(printf, 1, 2)));
};

namespace detail {
constexpr bool log_enabled(int level, int min_level) noexcept { return level >= min_level; }
} // namespace detail

#define LOG_TRACE(mod, fmt, ...)                                                   \
    do {                                                                           \
        if constexpr (detail::log_enabled(static_cast<int>(LogLevel::Trace), LOG_MIN_LEVEL)) \
            Log::write(LogLevel::Trace, (mod), (fmt), ##__VA_ARGS__);              \
    } while (0)

#define LOG_DEBUG(mod, fmt, ...)                                                   \
    do {                                                                           \
        if constexpr (detail::log_enabled(static_cast<int>(LogLevel::Debug), LOG_MIN_LEVEL)) \
            Log::write(LogLevel::Debug, (mod), (fmt), ##__VA_ARGS__);              \
    } while (0)

#define LOG_INFO(mod, fmt, ...)                                                    \
    do {                                                                           \
        if constexpr (detail::log_enabled(static_cast<int>(LogLevel::Info), LOG_MIN_LEVEL)) \
            Log::write(LogLevel::Info, (mod), (fmt), ##__VA_ARGS__);               \
    } while (0)

#define LOG_WARN(mod, fmt, ...)                                                    \
    do {                                                                           \
        if constexpr (detail::log_enabled(static_cast<int>(LogLevel::Warn), LOG_MIN_LEVEL)) \
            Log::write(LogLevel::Warn, (mod), (fmt), ##__VA_ARGS__);               \
    } while (0)

#define LOG_CRIT(mod, fmt, ...)                                                    \
    do {                                                                           \
        if constexpr (detail::log_enabled(static_cast<int>(LogLevel::Crit), LOG_MIN_LEVEL)) \
            Log::write(LogLevel::Crit, (mod), (fmt), ##__VA_ARGS__);               \
    } while (0)

#endif
