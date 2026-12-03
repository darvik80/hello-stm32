#include "iot/iot_metrics.h"

#include <cstdio>

#include "iot/iot_json.h"

namespace cogitor::iot {

etl::string_view format_metrics_json(char* buf,
                                     size_t cap,
                                     const MetricsSnapshot& m) noexcept
{
    JsonWriter w(buf, cap);
    // CPU load with one decimal place (permille -> "x.y"): sub-percent load stays visible.
    char cpu[16];
    std::snprintf(cpu, sizeof cpu, "%u.%u",
                  static_cast<unsigned>(m.cpu_permille / 10u),
                  static_cast<unsigned>(m.cpu_permille % 10u));
    w.begin_object();
    w.kv_int("uptimeSeconds", static_cast<int64_t>(m.uptime_s));
    w.kv_raw("cpuUsagePercent", etl::string_view(cpu));
    w.kv_int("freeHeap", static_cast<int64_t>(m.free_ram_bytes));
    if (m.min_free_ram_bytes > 0) {
        w.kv_int("minFreeHeap", static_cast<int64_t>(m.min_free_ram_bytes));
    }
    if (m.total_ram_bytes > 0) {
        w.kv_int("totalDram", static_cast<int64_t>(m.total_ram_bytes));
    }
    if (m.flash_total_bytes > 0) {
        w.kv_int("storageTotalBytes", static_cast<int64_t>(m.flash_total_bytes));
    }
    if (m.flash_used_bytes > 0) {
        w.kv_int("storageUsedBytes", static_cast<int64_t>(m.flash_used_bytes));
    }
    w.kv_bool("wifiConnected", m.wifi_connected);
    if (!m.wifi_ip.empty()) {
        w.kv_str("wifiIp", m.wifi_ip);
    }
    w.end_object();
    return w.ok() ? w.view() : etl::string_view();
}

MqttStatus IotMetrics::maybe_publish(IotClient& iot,
                                     uint32_t now_ms,
                                     const MetricsSnapshot& m) noexcept
{
    if (!iot.connected()) return MqttStatus::NotConnected;
    if (primed_ && (now_ms - last_pub_ms_ < interval_ms_)) {
        return MqttStatus::Ok;
    }

    char buf[288];
    const etl::string_view json = format_metrics_json(buf, sizeof buf, m);
    if (json.empty()) return MqttStatus::PacketTooLarge;

    const MqttStatus st = iot.publish_telemetry(json, Mqtt5Qos::AtLeastOnce);
    if (st == MqttStatus::Ok) {
        last_pub_ms_ = now_ms;
        primed_      = true;
    }
    return st;
}

} // namespace cogitor::iot
