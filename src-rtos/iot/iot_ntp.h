#ifndef IOT_IOT_NTP_H
#define IOT_IOT_NTP_H

#include <cstdint>

#include "etl/string.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

/**
 * @brief NTP time synchronization over Cogitor IoT MQTT (`v1/me/n/req` / `v1/me/n/res`).
 *
 * Computes the offset between the device's monotonic millisecond clock and
 * server UTC epoch time:
 *   rtt        = recv_ms - device_send_time
 *   server_now = server_send_time + rtt / 2
 *   offset_ms  = server_now - recv_ms
 */
class IotNtp {
public:
    static constexpr uint32_t kDefaultResyncMs = 600000u;   // 10 min
    static constexpr uint32_t kRetryMs         = 30000u;    // 30 s when unsynced
    static constexpr int64_t  kMaxRttMs        = 30000;

    explicit constexpr IotNtp(uint32_t resync_interval_ms = kDefaultResyncMs) noexcept
        : resync_interval_ms_(resync_interval_ms)
    {
    }

    /// Clear pending request state (call on MQTT reconnect).
    void reset() noexcept
    {
        pending_id_.clear();
        has_req_ = false;
    }

    /// Send an NTP request immediately.
    MqttStatus request_now(IotClient& iot, uint32_t now_ms) noexcept;

    /// Send an NTP request if never requested, or if resync/retry interval elapsed.
    MqttStatus maybe_resync(IotClient& iot, uint32_t now_ms) noexcept;

    /// Process an inbound NTP response. Returns true if accepted and offset updated.
    bool on_response(const NtpResponse& res, uint32_t recv_ms) noexcept;

    bool    synced() const noexcept    { return synced_; }
    int64_t offset_ms() const noexcept { return offset_ms_; }
    int64_t last_rtt_ms() const noexcept { return last_rtt_ms_; }

    /// Current UTC epoch in milliseconds when synced, else monotonic @p now_ms.
    int64_t epoch_ms(uint32_t now_ms) const noexcept
    {
        return synced_ ? (static_cast<int64_t>(now_ms) + offset_ms_)
                       : static_cast<int64_t>(now_ms);
    }

private:
    uint32_t        resync_interval_ms_;
    uint32_t        last_req_ms_ = 0;
    bool            has_req_     = false;
    bool            synced_      = false;
    int64_t         offset_ms_   = 0;
    int64_t         last_rtt_ms_ = 0;
    etl::string<16> pending_id_;
};

} // namespace cogitor::iot

#endif // IOT_IOT_NTP_H
