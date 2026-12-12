#ifndef IOT_IOT_LOG_SINK_H
#define IOT_IOT_LOG_SINK_H

#include <cstddef>
#include <cstdint>

#include "iot/iot_client.h"
#include "log.h"

namespace cogitor::iot {

/**
 * @brief Fixed-memory ring buffer that batches log records and publishes them
 *        to Cogitor IoT (`v1/me/l`) as a JSON array.
 *
 * Disabled by default; enable via set_enabled(true) or constructor flag.
 * Hardware-free and zero-allocation; optional lock/unlock hooks make push()
 * safe to call from any RTOS process while flush() runs in the IoT process.
 */
class IotLogSink {
public:
    static constexpr uint8_t kSlots      = 8;
    static constexpr size_t  kModuleCap  = 12;
    static constexpr size_t  kMessageCap = 96;
    static constexpr size_t  kBatchBuf   = 440;

    using LockFn = void (*)();

    explicit IotLogSink(bool enabled = false,
                        LockFn lock = nullptr,
                        LockFn unlock = nullptr) noexcept;

    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
    bool enabled() const noexcept { return enabled_; }

    /// Enqueue one log record. Drops oldest/newest cleanly when full; no-op when disabled.
    void push(uint32_t ts_ms, LogLevel level, const char* module, const char* message) noexcept;

    /// Format up to one batch from the ring and publish via iot.publish_logs().
    /// When @p epoch_offset_ms is non-zero (from NTP), it is added to each entry's ts.
    /// Returns number of records sent (0 if disabled, disconnected, empty, or send failed).
    uint8_t flush(IotClient& iot, int64_t epoch_offset_ms = 0);

    uint8_t pending() const noexcept;
    uint32_t dropped() const noexcept { return dropped_; }

private:
    struct Entry {
        uint32_t ts_ms = 0;
        LogLevel level = LogLevel::Info;
        char     module[kModuleCap]{};
        char     message[kMessageCap]{};
    };

    bool pop(Entry& out) noexcept;

    bool     enabled_    = false;
    bool     publishing_ = false;
    LockFn   lock_       = nullptr;
    LockFn   unlock_     = nullptr;

    Entry    ring_[kSlots];
    uint8_t  head_    = 0;
    uint8_t  tail_    = 0;
    uint32_t dropped_ = 0;
};

} // namespace cogitor::iot

#endif // IOT_IOT_LOG_SINK_H
