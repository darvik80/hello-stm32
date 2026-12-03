#ifndef IOT_IOT_COAP_CLIENT_H
#define IOT_IOT_COAP_CLIENT_H

#include <cstdint>

#include "coap/coap_client.h"
#include "etl/string.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

/**
 * @brief Cogitor IoT Platform device client (protocol v1) over CoAP (RFC 7252 + Observe RFC 7641).
 *
 * Implements the same IotClient interface as IotMqttClient using plain UDP CoAP:
 *   - Auth: `?token=<access_token>` Uri-Query parameter.
 *   - Payload: JSON (`Content-Format: 50`).
 *   - Resources: `/v1/t`, `/v1/a`, `/v1/e`, `/v1/l`, `/v1/s`, `/v1/ntp`, `/v1/r/res`.
 *   - Downlink: RFC 7641 Observe on `/v1/a/upd` (desired) and `/v1/r/cmd` (RPC).
 */
class IotCoapClient final : public IotClient {
public:
    IotCoapClient(CoapClient& coap, const IotConfig& cfg) noexcept;

    MqttStatus connect(uint32_t timeout_ms = kCoapDefaultTimeoutMs) override;
    MqttStatus poll(uint32_t timeout_ms) override;
    MqttStatus disconnect() override;
    bool       connected() const noexcept override { return coap_.connected(); }

    MqttStatus publish_telemetry(etl::string_view json,
                                 Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;
    MqttStatus publish_attributes(etl::string_view json,
                                  Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;
    MqttStatus publish_events(etl::string_view json,
                              Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;
    MqttStatus publish_logs(etl::string_view json,
                            Mqtt5Qos qos = Mqtt5Qos::AtMostOnce) override;

    MqttStatus request_attributes(bool reported_all,
                                  bool desired_all,
                                  Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;

    MqttStatus request_ntp(int64_t device_send_time_ms,
                           etl::string<16>* out_req_id = nullptr,
                           Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;

    MqttStatus respond_rpc(etl::string_view request_id,
                           int code,
                           etl::string_view message,
                           etl::string_view data_json = {},
                           Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) override;

    etl::string_view product_id() const noexcept override { return cfg_.product_id; }
    etl::string_view device_id() const noexcept override  { return cfg_.device_id; }

private:
    static MqttStatus map_status(CoapStatus st) noexcept;
    static uint32_t   decode_token_u32(const CoapMessage& msg) noexcept;

    void on_coap_notify(const CoapMessage& msg);
    MqttStatus post_json(etl::string_view path, etl::string_view json, Mqtt5Qos qos);

    CoapClient&     coap_;
    IotConfig       cfg_;
    etl::string<96> auth_query_;   ///< "token=<access_token>"
    uint32_t        obs_attr_tok_ = 0;
    uint32_t        obs_rpc_tok_  = 0;
};

} // namespace cogitor::iot

#endif // IOT_IOT_COAP_CLIENT_H
