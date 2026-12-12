#include "iot/iot_coap_client.h"

#include <cstdio>
#include <cstring>

#include "iot/iot_json.h"

namespace cogitor::iot {

namespace {

bool extract_id(etl::string_view json, etl::string<kIotRpcIdMax>& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, "id", raw) || raw.empty()) return false;
    if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
        raw = raw.substr(1, raw.size() - 2);
    }
    if (raw.size() > out.max_size()) return false;
    out.assign(raw.data(), raw.size());
    return true;
}

} // namespace

IotCoapClient::IotCoapClient(CoapClient& coap, const IotConfig& cfg) noexcept
    : coap_(coap), cfg_(cfg)
{
    if (!cfg_.access_token.empty()) {
        auth_query_.assign("token=");
        const size_t avail = auth_query_.max_size() - auth_query_.size();
        const size_t n     = (cfg_.access_token.size() < avail) ? cfg_.access_token.size() : avail;
        auth_query_.append(cfg_.access_token.data(), n);
    }
    coap_.set_notify_callback(
        CoapNotifyCallback::create<IotCoapClient, &IotCoapClient::on_coap_notify>(*this));
}

MqttStatus IotCoapClient::map_status(CoapStatus st) noexcept
{
    switch (st) {
    case CoapStatus::Ok:             return MqttStatus::Ok;
    case CoapStatus::Timeout:        return MqttStatus::Timeout;
    case CoapStatus::NotConnected:   return MqttStatus::NotConnected;
    case CoapStatus::BufferTooSmall: return MqttStatus::PacketTooLarge;
    case CoapStatus::IoError:        return MqttStatus::ConnectionLost;
    case CoapStatus::ProtocolError:  return MqttStatus::ProtocolError;
    case CoapStatus::ServerError:    return MqttStatus::Rejected;
    default:                         return MqttStatus::ProtocolError;
    }
}

uint32_t IotCoapClient::decode_token_u32(const CoapMessage& msg) noexcept
{
    if (msg.token_len != 4u) return 0;
    return (static_cast<uint32_t>(msg.token[0]) << 24) |
           (static_cast<uint32_t>(msg.token[1]) << 16) |
           (static_cast<uint32_t>(msg.token[2]) << 8) |
           static_cast<uint32_t>(msg.token[3]);
}

MqttStatus IotCoapClient::connect(uint32_t timeout_ms)
{
    if (cfg_.host.empty() || cfg_.access_token.empty()) {
        return MqttStatus::InvalidArgument;
    }

    obs_attr_tok_ = 0;
    obs_rpc_tok_  = 0;

    if (!coap_.open(cfg_.host, cfg_.port, timeout_ms)) {
        return MqttStatus::ConnectionLost;
    }

    // Mark device online and verify server reachability.
    const CoapStatus st = coap_.request(
        CoapType::Confirmable, CoapCode::Post, "/v1/s", auth_query_,
        CoapContentFormat::ApplicationJson, "{\"online\":true}", nullptr, timeout_ms);
    if (st != CoapStatus::Ok) {
        coap_.close();
        return map_status(st);
    }

    // Register Observe subscriptions for downlink desired attributes and RPC commands.
    // Failure to observe is non-fatal for uplink, so we keep the link open if either fails.
    (void)coap_.observe("/v1/a/upd", auth_query_, obs_attr_tok_, nullptr, timeout_ms);
    (void)coap_.observe("/v1/r/cmd", auth_query_, obs_rpc_tok_, nullptr, timeout_ms);

    return MqttStatus::Ok;
}

MqttStatus IotCoapClient::poll(uint32_t timeout_ms)
{
    const CoapStatus st = coap_.poll(timeout_ms);
    if (pending_rpc_.active) {
        dispatch_pending_rpc();
    }
    return map_status(st);
}

MqttStatus IotCoapClient::disconnect()
{
    if (coap_.connected()) {
        (void)coap_.request(CoapType::NonConfirmable, CoapCode::Post, "/v1/s", auth_query_,
                            CoapContentFormat::ApplicationJson,
                            "{\"online\":false,\"reason\":\"disconnect\"}");
        coap_.close();
    }
    obs_attr_tok_ = 0;
    obs_rpc_tok_  = 0;
    return MqttStatus::Ok;
}

MqttStatus IotCoapClient::post_json(etl::string_view path, etl::string_view json, Mqtt5Qos qos)
{
    if (!coap_.connected()) return MqttStatus::NotConnected;
    const CoapType t = (qos == Mqtt5Qos::AtMostOnce) ? CoapType::NonConfirmable
                                                     : CoapType::Confirmable;
    return map_status(coap_.request(t, CoapCode::Post, path, auth_query_,
                                    CoapContentFormat::ApplicationJson, json));
}

MqttStatus IotCoapClient::publish_telemetry(etl::string_view json, Mqtt5Qos qos)
{
    return post_json("/v1/t", json, qos);
}

MqttStatus IotCoapClient::publish_attributes(etl::string_view json, Mqtt5Qos qos)
{
    return post_json("/v1/a", json, qos);
}

MqttStatus IotCoapClient::publish_events(etl::string_view json, Mqtt5Qos qos)
{
    return post_json("/v1/e", json, qos);
}

MqttStatus IotCoapClient::publish_logs(etl::string_view json, Mqtt5Qos qos)
{
    return post_json("/v1/l", json, qos);
}

MqttStatus IotCoapClient::request_attributes(bool /*reported_all*/, bool /*desired_all*/, Mqtt5Qos /*qos*/)
{
    if (!coap_.connected()) return MqttStatus::NotConnected;

    CoapMessage resp;
    const CoapStatus st = coap_.request(CoapType::Confirmable, CoapCode::Get, "/v1/a",
                                        auth_query_, -1, {}, &resp);
    if (st != CoapStatus::Ok) return map_status(st);

    if (!resp.payload.empty() && on_attr_response_.is_valid()) {
        on_attr_response_(etl::string_view{}, resp.payload);
    }
    return MqttStatus::Ok;
}

MqttStatus IotCoapClient::request_ntp(int64_t device_send_time_ms,
                                      etl::string<16>* out_req_id,
                                      Mqtt5Qos /*qos*/)
{
    if (!coap_.connected()) return MqttStatus::NotConnected;

    char id_buf[16];
    const int n = std::snprintf(id_buf, sizeof id_buf, "%lu",
                                static_cast<unsigned long>(next_req_id_++));
    if (n <= 0) return MqttStatus::PacketTooLarge;
    const etl::string_view req_id(id_buf, static_cast<size_t>(n));
    if (out_req_id) out_req_id->assign(req_id.data(), req_id.size());

    char buf[96];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("id", req_id);
    w.kv_int("deviceSendTime", device_send_time_ms);
    w.end_object();
    if (!w.ok()) return MqttStatus::PacketTooLarge;

    CoapMessage resp;
    const CoapStatus st = coap_.request(CoapType::Confirmable, CoapCode::Post, "/v1/ntp",
                                        auth_query_, CoapContentFormat::ApplicationJson,
                                        w.view(), &resp);
    if (st != CoapStatus::Ok) return map_status(st);

    if (!resp.payload.empty() && on_ntp_response_.is_valid()) {
        NtpResponse r;
        r.request_id = req_id;
        (void)json_get_int(resp.payload, "deviceSendTime", r.device_send_time);
        (void)json_get_int(resp.payload, "serverRecvTime", r.server_recv_time);
        (void)json_get_int(resp.payload, "serverSendTime", r.server_send_time);
        on_ntp_response_(r);
    }
    return MqttStatus::Ok;
}

MqttStatus IotCoapClient::respond_rpc(etl::string_view request_id,
                                      int code,
                                      etl::string_view message,
                                      etl::string_view data_json,
                                      Mqtt5Qos qos)
{
    char buf[kIotRpcRespMax];
    JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_str("id", request_id);
    w.kv_int("code", code);
    if (!message.empty()) {
        w.kv_str("message", message);
    }
    if (!data_json.empty()) {
        w.kv_raw("data", data_json);
    }
    w.end_object();
    if (!w.ok()) return MqttStatus::PacketTooLarge;
    return post_json("/v1/r/res", w.view(), qos);
}

void IotCoapClient::on_coap_notify(const CoapMessage& msg)
{
    if (msg.payload.empty()) return;
    const uint32_t tok = decode_token_u32(msg);

    if (tok != 0 && tok == obs_attr_tok_) {
        if (on_attr_update_.is_valid()) {
            on_attr_update_(msg.payload);
        }
        return;
    }

    if (tok != 0 && tok == obs_rpc_tok_) {
        if (pending_rpc_.active) return;
        etl::string<kIotRpcIdMax> id;
        etl::string_view method;
        if (!extract_id(msg.payload, id) || !json_get_string(msg.payload, "method", method)) {
            return;
        }
        if (method.size() > pending_rpc_.method.max_size()) return;

        etl::string_view params;
        if (!json_find_raw(msg.payload, "params", params)) {
            params = "{}";
        }
        if (params.size() > pending_rpc_.params.max_size()) return;

        pending_rpc_.id = id;
        pending_rpc_.method.assign(method.data(), method.size());
        pending_rpc_.params.assign(params.data(), params.size());
        pending_rpc_.active = true;
    }
}

} // namespace cogitor::iot
