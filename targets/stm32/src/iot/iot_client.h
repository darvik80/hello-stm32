#ifndef IOT_IOT_CLIENT_H
#define IOT_IOT_CLIENT_H

#include <cstddef>
#include <cstdint>

#include "etl/delegate.h"
#include "etl/string.h"
#include "etl/string_view.h"
#include "iot/iot_rpc.h"
#include "iot/iot_topics.h"
#include "mqtt/mqtt_client.h"

namespace cogitor::iot {

/// Max JSON size for `rpc-list` response payload.
constexpr size_t kIotRpcListMax = 896;

/// Max JSON size for a single RPC response envelope (`{"id":...,"code":...,"message":...,"data":...}`).
constexpr size_t kIotRpcRespMax = 960;

/// Max size of a queued inbound RPC request (dispatched outside MqttClient's callback).
constexpr size_t kIotRpcIdMax     = 32;
constexpr size_t kIotRpcMethodMax = 32;
constexpr size_t kIotRpcParamsMax = 256;

/// Connection parameters for Cogitor IoT Platform (protocol v1).
/// All string_views are non-owning and must outlive IotClient.
struct IotConfig {
    etl::string_view host;
    uint16_t         port         = 1883;
    etl::string_view product_id;
    etl::string_view device_id;
    etl::string_view access_token;
    TopicStyle       topic_style  = TopicStyle::Short;
    uint16_t         keep_alive_s = 60;
};

struct NtpResponse {
    etl::string_view request_id;
    int64_t          device_send_time = 0;
    int64_t          server_recv_time = 0;
    int64_t          server_send_time = 0;
};

using AttributeUpdateCallback   = etl::delegate<void(etl::string_view payload_json)>;
using AttributeResponseCallback = etl::delegate<void(etl::string_view request_id,
                                                     etl::string_view payload_json)>;
using NtpResponseCallback       = etl::delegate<void(const NtpResponse&)>;

/**
 * @brief Transport-independent interface for Cogitor IoT Platform (protocol v1).
 *
 * Implemented by IotMqttClient (MQTT 5.0 over TCP/TLS) and IotCoapClient
 * (CoAP RFC 7252 + Observe RFC 7641 over UDP).
 */
class IotClient {
public:
    virtual ~IotClient() = default;

    virtual MqttStatus connect(uint32_t timeout_ms = kMqttAckTimeoutMs) = 0;
    virtual MqttStatus poll(uint32_t timeout_ms)                        = 0;
    virtual MqttStatus disconnect()                                     = 0;
    virtual bool       connected() const noexcept                       = 0;

    //--- Uplink publishing ---
    virtual MqttStatus publish_telemetry(etl::string_view json,
                                         Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce)  = 0;
    virtual MqttStatus publish_attributes(etl::string_view json,
                                          Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) = 0;
    virtual MqttStatus publish_events(etl::string_view json,
                                      Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce)     = 0;
    virtual MqttStatus publish_logs(etl::string_view json,
                                    Mqtt5Qos qos = Mqtt5Qos::AtMostOnce)        = 0;

    /// Request reported and/or desired attributes from the platform.
    virtual MqttStatus request_attributes(bool reported_all,
                                          bool desired_all,
                                          Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce) = 0;

    /// Send an NTP time-sync request.
    virtual MqttStatus request_ntp(int64_t device_send_time_ms,
                                   etl::string<16>* out_req_id = nullptr,
                                   Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce)        = 0;

    /// Send an RPC response.
    virtual MqttStatus respond_rpc(etl::string_view request_id,
                                   int code,
                                   etl::string_view message,
                                   etl::string_view data_json = {},
                                   Mqtt5Qos qos = Mqtt5Qos::AtLeastOnce)        = 0;

    //--- Registration & callbacks ---
    RpcRegistry&       rpc() noexcept       { return rpc_; }
    const RpcRegistry& rpc() const noexcept { return rpc_; }

    void set_attribute_update_callback(AttributeUpdateCallback cb) noexcept { on_attr_update_ = cb; }
    void set_attribute_response_callback(AttributeResponseCallback cb) noexcept { on_attr_response_ = cb; }
    void set_ntp_response_callback(NtpResponseCallback cb) noexcept { on_ntp_response_ = cb; }

    virtual etl::string_view product_id() const noexcept = 0;
    virtual etl::string_view device_id() const noexcept  = 0;

protected:
    struct PendingRpc {
        bool                              active = false;
        etl::string<kIotRpcIdMax>         id;
        etl::string<kIotRpcMethodMax>     method;
        etl::string<kIotRpcParamsMax>     params;
    };

    void dispatch_pending_rpc();

    RpcRegistry               rpc_;
    PendingRpc                pending_rpc_;
    uint32_t                  next_req_id_ = 1;
    AttributeUpdateCallback   on_attr_update_;
    AttributeResponseCallback on_attr_response_;
    NtpResponseCallback       on_ntp_response_;
};

/**
 * @brief Cogitor IoT Platform device client (protocol v1) over MqttClient.
 *
 * Adapted from embed-framework's cogitor_iot for STM32F4 + scmRTOS + ETL:
 *   - Zero heap allocation (no std::string, no cJSON).
 *   - Auth: client_id = username = "{product_id}.{device_id}", password = access_token.
 *   - LWT: retained QoS 1 offline JSON on status topic (`v1/me/s` or `.../up/status`).
 *   - On connect: subscribes to downstream (`v1/me/#` or `.../down/#`) with QoS 1.
 *   - Inbound RPCs are queued during MqttClient's publish callback and dispatched in
 *     poll() right after MqttClient::poll() returns, so RPC handlers can call
 *     respond_rpc() / publish_attributes() without hitting MqttStatus::Busy.
 */
class IotMqttClient final : public IotClient {
public:
    IotMqttClient(MqttClient& mqtt, const IotConfig& cfg) noexcept;

    MqttStatus connect(uint32_t timeout_ms = kMqttAckTimeoutMs) override;
    MqttStatus poll(uint32_t timeout_ms) override;
    MqttStatus disconnect() override;
    bool       connected() const noexcept override { return mqtt_.connected(); }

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

    const IotTopics& topics() const noexcept { return topics_; }
    etl::string_view product_id() const noexcept override { return cfg_.product_id; }
    etl::string_view device_id() const noexcept override  { return cfg_.device_id; }

private:
    void on_mqtt_publish(const Mqtt5Publish& msg);
    MqttStatus publish_raw(etl::string_view topic, etl::string_view json, Mqtt5Qos qos);

    MqttClient&               mqtt_;
    IotConfig                 cfg_;
    IotTopics                 topics_;
};

} // namespace cogitor::iot

#endif // IOT_IOT_CLIENT_H
