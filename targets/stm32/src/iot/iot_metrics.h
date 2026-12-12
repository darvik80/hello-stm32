#ifndef IOT_IOT_METRICS_H
#define IOT_IOT_METRICS_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

/// Snapshot of STM32 system metrics sent as Cogitor IoT telemetry.
struct MetricsSnapshot {
    uint32_t         uptime_s           = 0;
    uint16_t         cpu_permille       = 0;   ///< CPU load in 1/1000 (0..1000); published as percent with 1 decimal
    uint32_t         free_ram_bytes     = 0;
    uint32_t         min_free_ram_bytes = 0;
    uint32_t         total_ram_bytes    = 0;
    uint32_t         flash_total_bytes  = 0;
    uint32_t         flash_used_bytes   = 0;
    bool             wifi_connected     = true;
    etl::string_view wifi_ip;
};

/// Format metrics telemetry JSON into @p buf. Returns view (empty on overflow).
etl::string_view format_metrics_json(char* buf,
                                     size_t cap,
                                     const MetricsSnapshot& m) noexcept;

/// Periodic telemetry publisher for system metrics.
class IotMetrics {
public:
    explicit constexpr IotMetrics(uint32_t interval_ms = 30000u) noexcept
        : interval_ms_(interval_ms)
    {
    }

    void reset(uint32_t now_ms) noexcept
    {
        last_pub_ms_ = now_ms;
        primed_      = true;
    }

    /// Publish telemetry if @p interval_ms_ has elapsed since the last publish.
    MqttStatus maybe_publish(IotClient& iot,
                             uint32_t now_ms,
                             const MetricsSnapshot& m) noexcept;

private:
    uint32_t interval_ms_;
    uint32_t last_pub_ms_ = 0;
    bool     primed_      = false;
};

} // namespace cogitor::iot

#endif // IOT_IOT_METRICS_H
