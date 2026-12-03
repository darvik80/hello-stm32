#include "iot/iot_client.h"
#include "iot/iot_json.h"

namespace cogitor::iot {

namespace {

constexpr etl::string_view kLwtOfflineJson = R"({"online":false,"ts":0,"reason":"lwt"})";

void format_u32(uint32_t v, etl::string<12>& out) noexcept
{
    char tmp[12];
    size_t n = 0;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v != 0);
    out.clear();
    while (n > 0) out.push_back(tmp[--n]);
}

/// Extract `"id"` as either a JSON string or a JSON number token.
bool extract_id(etl::string_view json, etl::string_view& out) noexcept
{
    if (json_get_string(json, "id", out)) return true;
    etl::string_view raw;
    if (json_find_raw(json, "id", raw) && !raw.empty()) {
        // Accept integer/number id as raw digits.
        if (raw[0] >= '0' && raw[0] <= '9') {
            out = raw;
            return true;
        }
    }
    return false;
}

} // namespace

IotMqttClient::IotMqttClient(MqttClient& mqtt, const IotConfig& cfg) noexcept
    : mqtt_(mqtt)
    , cfg_(cfg)
    , topics_(cfg.product_id, cfg.device_id, cfg.topic_style)
{
    mqtt_.set_publish_callback(
        Mqtt5PublishCallback::create<IotMqttClient, &IotMqttClient::on_mqtt_publish>(*this));
}

MqttStatus IotMqttClient::connect(uint32_t timeout_ms)
{
    if (cfg_.host.empty() || cfg_.product_id.empty() || cfg_.device_id.empty()) {
        return MqttStatus::InvalidArgument;
    }

    // client_id = username = "{product_id}.{device_id}"
    etl::string<64> user;
    if (cfg_.product_id.size() + 1u + cfg_.device_id.size() > user.max_size()) {
        return MqttStatus::InvalidArgument;
    }
    user.append(cfg_.product_id.data(), cfg_.product_id.size());
    user.push_back('.');
    user.append(cfg_.device_id.data(), cfg_.device_id.size());

    const TopicBuf will_topic = topics_.status_publish();
    if (will_topic.empty()) return MqttStatus::InvalidArgument;

    Mqtt5Will will;
    will.topic   = etl::string_view(will_topic.data(), will_topic.size());
    will.payload = etl::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(kLwtOfflineJson.data()), kLwtOfflineJson.size());
    will.qos     = Mqtt5Qos::AtLeastOnce;
    will.retain  = true;

    Mqtt5Connect c;
    c.client_id    = etl::string_view(user.data(), user.size());
    c.username     = etl::string_view(user.data(), user.size());
    c.password     = etl::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(cfg_.access_token.data()), cfg_.access_token.size());
    c.keep_alive_s = cfg_.keep_alive_s;
    c.clean_start  = true;
    c.will         = &will;

    pending_rpc_.active = false;

    const Mqtt5ConnAck ack = mqtt_.connect(cfg_.host, cfg_.port, c, timeout_ms);
    if (ack.status != MqttStatus::Ok) {
        return ack.status;
    }

    // Subscribe downstream: v1/me/# or iot/v1/{product}/{device}/down/#
    const TopicBuf sub_topic = topics_.downstream_subscribe();
    if (sub_topic.empty()) {
        mqtt_.disconnect();
        return MqttStatus::InvalidArgument;
    }
    const Mqtt5Subscription sub{etl::string_view(sub_topic.data(), sub_topic.size()),
                                Mqtt5Qos::AtLeastOnce};
    const Mqtt5SubAck sub_ack = mqtt_.subscribe(Mqtt5Subscribe{etl::span<const Mqtt5Subscription>(&sub, 1)});
    if (sub_ack.status != MqttStatus::Ok) {
        return sub_ack.status;
    }
    if (sub_ack.count != 1 || sub_ack.codes[0] >= Mqtt5Reason::UnspecifiedError) {
        mqtt_.disconnect();
        return MqttStatus::Rejected;
    }
    return MqttStatus::Ok;
}

MqttStatus IotMqttClient::poll(uint32_t timeout_ms)
{
    const MqttStatus st = mqtt_.poll(timeout_ms);
    if (st != MqttStatus::Ok) return st;
    if (pending_rpc_.active) {
        dispatch_pending_rpc();
    }
    return MqttStatus::Ok;
}

MqttStatus IotMqttClient::disconnect()
{
    pending_rpc_.active = false;
    return mqtt_.disconnect();
}

MqttStatus IotMqttClient::publish_raw(etl::string_view topic, etl::string_view json, Mqtt5Qos qos)
{
    if (topic.empty() || json.empty()) return MqttStatus::InvalidArgument;
    Mqtt5Publish m;
    m.topic           = topic;
    m.payload         = etl::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(json.data()), json.size());
    m.qos             = qos;
    m.payload_is_utf8 = true;
    return mqtt_.publish(m).status;
}

MqttStatus IotMqttClient::publish_telemetry(etl::string_view json, Mqtt5Qos qos)
{
    const TopicBuf t = topics_.telemetry_publish();
    return publish_raw(etl::string_view(t.data(), t.size()), json, qos);
}

MqttStatus IotMqttClient::publish_attributes(etl::string_view json, Mqtt5Qos qos)
{
    const TopicBuf t = topics_.attributes_report();
    return publish_raw(etl::string_view(t.data(), t.size()), json, qos);
}

MqttStatus IotMqttClient::publish_events(etl::string_view json, Mqtt5Qos qos)
{
    const TopicBuf t = topics_.events_post();
    return publish_raw(etl::string_view(t.data(), t.size()), json, qos);
}

MqttStatus IotMqttClient::publish_logs(etl::string_view json, Mqtt5Qos qos)
{
    const TopicBuf t = topics_.logs_report();
    return publish_raw(etl::string_view(t.data(), t.size()), json, qos);
}

MqttStatus IotMqttClient::request_attributes(bool reported_all, bool desired_all, Mqtt5Qos qos)
{
    if (!reported_all && !desired_all) return MqttStatus::InvalidArgument;

    etl::string<12> req_id;
    const uint32_t id = next_req_id_++;
    if (next_req_id_ == 0) next_req_id_ = 1;
    format_u32(id, req_id);

    char buf[96];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("id", etl::string_view(req_id.data(), req_id.size()));
    if (reported_all) {
        w.key("reported");
        w.begin_array();
        w.value_str("*");
        w.end_array();
    }
    if (desired_all) {
        w.key("desired");
        w.begin_array();
        w.value_str("*");
        w.end_array();
    }
    w.end_object();
    if (!w.ok()) return MqttStatus::InvalidArgument;

    const TopicBuf t = topics_.attributes_request();
    return publish_raw(etl::string_view(t.data(), t.size()), w.view(), qos);
}

MqttStatus IotMqttClient::request_ntp(int64_t device_send_time_ms,
                                  etl::string<16>* out_req_id,
                                  Mqtt5Qos qos)
{
    etl::string<12> req_id;
    const uint32_t id = next_req_id_++;
    if (next_req_id_ == 0) next_req_id_ = 1;
    format_u32(id, req_id);

    if (out_req_id) {
        out_req_id->assign(req_id.data(), req_id.size());
    }

    char buf[96];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("id", etl::string_view(req_id.data(), req_id.size()));
    w.kv_int("deviceSendTime", device_send_time_ms);
    w.end_object();
    if (!w.ok()) return MqttStatus::PacketTooLarge;

    const TopicBuf t = topics_.ntp_request();
    return publish_raw(etl::string_view(t.data(), t.size()), w.view(), qos);
}

MqttStatus IotMqttClient::respond_rpc(etl::string_view request_id,
                                  int code,
                                  etl::string_view message,
                                  etl::string_view data_json,
                                  Mqtt5Qos qos)
{
    if (request_id.empty()) return MqttStatus::InvalidArgument;

    char buf[kIotRpcRespMax];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("id", request_id);
    w.kv_int("code", code);
    w.kv_str("message", message);
    if (!data_json.empty()) {
        w.kv_raw("data", data_json);
    } else {
        w.kv_null("data");
    }
    w.end_object();
    if (!w.ok()) return MqttStatus::PacketTooLarge;

    const TopicBuf t = topics_.rpc_response();
    return publish_raw(etl::string_view(t.data(), t.size()), w.view(), qos);
}

void IotMqttClient::on_mqtt_publish(const Mqtt5Publish& msg)
{
    // Short-style `v1/me/#` also echoes device uplinks — ignore them.
    if (IotTopics::is_uplink(msg.topic)) return;

    const etl::string_view payload(
        msg.payload.size() ? reinterpret_cast<const char*>(msg.payload.data()) : "",
        msg.payload.size());

    if (IotTopics::is_rpc_request(msg.topic)) {
        etl::string_view id;
        etl::string_view method;
        if (!extract_id(payload, id) || !json_get_string(payload, "method", method)) {
            return;
        }
        etl::string_view params;
        json_find_raw(payload, "params", params);

        if (id.size() > pending_rpc_.id.max_size() ||
            method.size() > pending_rpc_.method.max_size() ||
            params.size() > pending_rpc_.params.max_size()) {
            return;
        }

        pending_rpc_.id.assign(id.data(), id.size());
        pending_rpc_.method.assign(method.data(), method.size());
        pending_rpc_.params.assign(params.data(), params.size());
        pending_rpc_.active = true;
        return;
    }

    if (IotTopics::is_attribute_update(msg.topic)) {
        if (on_attr_update_.is_valid()) {
            on_attr_update_(payload);
        }
        return;
    }

    if (IotTopics::is_attribute_response(msg.topic)) {
        if (on_attr_response_.is_valid()) {
            etl::string_view id;
            extract_id(payload, id);
            on_attr_response_(id, payload);
        }
        return;
    }

    if (IotTopics::is_ntp_response(msg.topic)) {
        if (on_ntp_response_.is_valid()) {
            NtpResponse res{};
            extract_id(payload, res.request_id);
            json_get_int(payload, "deviceSendTime", res.device_send_time);
            json_get_int(payload, "serverRecvTime", res.server_recv_time);
            json_get_int(payload, "serverSendTime", res.server_send_time);
            on_ntp_response_(res);
        }
        return;
    }
}

void IotClient::dispatch_pending_rpc()
{
    // Copy out and clear active flag before dispatching.
    const etl::string<kIotRpcIdMax>     id     = pending_rpc_.id;
    const etl::string<kIotRpcMethodMax> method = pending_rpc_.method;
    const etl::string<kIotRpcParamsMax> params = pending_rpc_.params;
    pending_rpc_.active = false;

    const etl::string_view id_v(id.data(), id.size());
    const etl::string_view method_v(method.data(), method.size());
    const etl::string_view params_v(params.data(), params.size());

    if (!rpc_.dispatch(*this, id_v, method_v, params_v)) {
        respond_rpc(id_v, 404, "unknown method");
    }
}

} // namespace cogitor::iot
