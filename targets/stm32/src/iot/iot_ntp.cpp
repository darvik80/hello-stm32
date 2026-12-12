#include "iot/iot_ntp.h"

namespace cogitor::iot {

MqttStatus IotNtp::request_now(IotClient& iot, uint32_t now_ms) noexcept
{
    if (!iot.connected()) return MqttStatus::NotConnected;

    etl::string<16> req_id;
    const MqttStatus st = iot.request_ntp(static_cast<int64_t>(now_ms), &req_id);
    if (st == MqttStatus::Ok) {
        pending_id_  = req_id;
        last_req_ms_ = now_ms;
        has_req_     = true;
    }
    return st;
}

MqttStatus IotNtp::maybe_resync(IotClient& iot, uint32_t now_ms) noexcept
{
    if (!iot.connected()) return MqttStatus::NotConnected;

    const uint32_t interval = synced_ ? resync_interval_ms_ : kRetryMs;
    if (!has_req_ || (now_ms - last_req_ms_ >= interval)) {
        return request_now(iot, now_ms);
    }
    return MqttStatus::Ok;
}

bool IotNtp::on_response(const NtpResponse& res, uint32_t recv_ms) noexcept
{
    if (pending_id_.empty()) return false;
    if (res.request_id != etl::string_view(pending_id_.data(), pending_id_.size())) {
        return false;
    }

    const int64_t recv = static_cast<int64_t>(recv_ms);
    const int64_t rtt  = recv - res.device_send_time;
    if (rtt < 0 || rtt > kMaxRttMs) {
        return false;
    }

    const int64_t server_now = res.server_send_time + rtt / 2;
    offset_ms_   = server_now - recv;
    last_rtt_ms_ = rtt;
    synced_      = true;
    pending_id_.clear();
    return true;
}

} // namespace cogitor::iot
