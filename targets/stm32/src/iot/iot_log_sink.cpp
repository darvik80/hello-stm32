#include "iot/iot_log_sink.h"

#include <cstring>

#include "iot/iot_json.h"

namespace cogitor::iot {

namespace {

void copy_z(char* dst, size_t cap, const char* src) noexcept
{
    if (!cap) return;
    if (!src) { dst[0] = '\0'; return; }
    const size_t len = std::strlen(src);
    const size_t n   = (len < cap - 1u) ? len : (cap - 1u);
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

} // namespace

IotLogSink::IotLogSink(bool enabled, LockFn lock, LockFn unlock) noexcept
    : enabled_(enabled), lock_(lock), unlock_(unlock)
{
}

void IotLogSink::push(uint32_t ts_ms, LogLevel level,
                      const char* module, const char* message) noexcept
{
    if (!enabled_ || publishing_) return;

    if (lock_) lock_();
    const uint8_t next = static_cast<uint8_t>((head_ + 1u) % kSlots);
    if (next == tail_) {
        ++dropped_;
        if (unlock_) unlock_();
        return;
    }
    Entry& e = ring_[head_];
    e.ts_ms  = ts_ms;
    e.level  = level;
    copy_z(e.module, sizeof e.module, (module && module[0]) ? module : "app");
    copy_z(e.message, sizeof e.message, message);
    head_ = next;
    if (unlock_) unlock_();
}

bool IotLogSink::pop(Entry& out) noexcept
{
    if (lock_) lock_();
    if (tail_ == head_) {
        if (unlock_) unlock_();
        return false;
    }
    out   = ring_[tail_];
    tail_ = static_cast<uint8_t>((tail_ + 1u) % kSlots);
    if (unlock_) unlock_();
    return true;
}

uint8_t IotLogSink::pending() const noexcept
{
    if (lock_) lock_();
    const uint8_t n = static_cast<uint8_t>((head_ + kSlots - tail_) % kSlots);
    if (unlock_) unlock_();
    return n;
}

uint8_t IotLogSink::flush(IotClient& iot, int64_t epoch_offset_ms)
{
    if (!enabled_ || publishing_ || !iot.connected()) return 0;

    char buf[kBatchBuf];
    JsonWriter w(buf, sizeof buf);
    w.begin_array();

    uint8_t count = 0;
    Entry e;
    while (count < kSlots) {
        // Peek-check space: worst-case one entry is ~170 B; stop if < 180 B left
        // (unless this is the very first entry in the batch).
        if (count > 0 && (sizeof buf - w.size()) < 180u) break;
        if (!pop(e)) break;

        w.begin_object();
        w.kv_int("ts", static_cast<int64_t>(e.ts_ms) + epoch_offset_ms);
        w.kv_str("level", etl::string_view(Log::level_name(e.level)));
        w.kv_str("module", etl::string_view(e.module));
        w.kv_str("message", etl::string_view(e.message));
        w.end_object();
        ++count;
    }

    if (count == 0) return 0;

    w.end_array();
    if (!w.ok()) return 0;

    publishing_ = true;
    const MqttStatus st = iot.publish_logs(w.view(), Mqtt5Qos::AtMostOnce);
    publishing_ = false;

    return (st == MqttStatus::Ok) ? count : 0;
}

} // namespace cogitor::iot
