#include "iot/iot_metrics.h"
#include "iot/iot_json.h"

namespace cogitor::iot {

etl::string_view format_metrics_json(char* buf,
                                     size_t cap,
                                     const MetricsSnapshot& m) noexcept
{
    JsonWriter w(buf, cap);
    w.begin_object();
    w.kv_int("uptimeSeconds", static_cast<int64_t>(m.uptime_s));
    w.kv_int("cpuUsagePercent", static_cast<int64_t>(m.cpu_usage_pct));
    w.kv_int("freeRam", static_cast<int64_t>(m.free_ram_bytes));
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

    char buf[192];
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
