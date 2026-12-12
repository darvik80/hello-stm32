#ifndef IOT_IOT_TOPICS_H
#define IOT_IOT_TOPICS_H

#include <cstdint>

#include "etl/string.h"
#include "etl/string_view.h"
#include "mqtt/mqtt_types.h"

namespace cogitor::iot {

/// Topic naming style for Cogitor IoT protocol v1.
enum class TopicStyle : uint8_t {
    Short, ///< v1/me/t, v1/me/a, v1/me/r/req, ...
    Full,  ///< iot/v1/{product}/{device}/up|down/...
};

/// Fixed-capacity topic buffer matching the MQTT client's topic limit.
using TopicBuf = etl::string<kMqttTopicMax>;

/// Short-style absolute topics (protocol v1).
namespace short_topic {
constexpr etl::string_view kStatus             = "v1/me/s";
constexpr etl::string_view kTelemetry          = "v1/me/t";
constexpr etl::string_view kEvents             = "v1/me/e";
constexpr etl::string_view kAttributesReport   = "v1/me/a";
constexpr etl::string_view kAttributesRequest  = "v1/me/a/req";
constexpr etl::string_view kAttributesResponse = "v1/me/a/res";
constexpr etl::string_view kAttributesUpdate   = "v1/me/a/upd";
constexpr etl::string_view kRpcRequest         = "v1/me/r/req";
constexpr etl::string_view kRpcResponse        = "v1/me/r/res";
constexpr etl::string_view kRpcClientRequest   = "v1/me/r/creq";
constexpr etl::string_view kRpcClientResponse  = "v1/me/r/cres";
constexpr etl::string_view kNtpRequest         = "v1/me/n/req";
constexpr etl::string_view kNtpResponse        = "v1/me/n/res";
constexpr etl::string_view kOtaVersion         = "v1/me/o/ver";
constexpr etl::string_view kOtaQuery           = "v1/me/o/q";
constexpr etl::string_view kOtaUpdate          = "v1/me/o/upd";
constexpr etl::string_view kOtaCancel          = "v1/me/o/can";
constexpr etl::string_view kOtaProgress        = "v1/me/o/p";
constexpr etl::string_view kLogs               = "v1/me/l";
constexpr etl::string_view kDownstream         = "v1/me/#";
} // namespace short_topic

/// Full-style path suffixes (ends-with match).
namespace full_suffix {
constexpr etl::string_view kStatus             = "/up/status";
constexpr etl::string_view kTelemetry          = "/up/telemetry/data";
constexpr etl::string_view kEvents             = "/up/events/post";
constexpr etl::string_view kAttributesReport   = "/up/attributes/report";
constexpr etl::string_view kAttributesRequest  = "/up/attributes/request";
constexpr etl::string_view kAttributesResponse = "/down/attributes/response";
constexpr etl::string_view kAttributesUpdate   = "/down/attributes/update";
constexpr etl::string_view kRpcRequest         = "/down/rpc/request";
constexpr etl::string_view kRpcResponse        = "/up/rpc/response";
constexpr etl::string_view kRpcClientRequest   = "/up/rpc/request";
constexpr etl::string_view kRpcClientResponse  = "/down/rpc/response";
constexpr etl::string_view kNtpRequest         = "/up/ntp/request";
constexpr etl::string_view kNtpResponse        = "/down/ntp/response";
constexpr etl::string_view kOtaVersion         = "/up/ota/version";
constexpr etl::string_view kOtaQuery           = "/up/ota/query";
constexpr etl::string_view kOtaUpdate          = "/down/ota/update";
constexpr etl::string_view kOtaCancel          = "/down/ota/cancel";
constexpr etl::string_view kOtaProgress        = "/up/ota/progress";
constexpr etl::string_view kLogs               = "/up/logs/report";
constexpr etl::string_view kUpSegment          = "/up/";
} // namespace full_suffix

/**
 * @brief Zero-allocation topic builder and classifier for Cogitor IoT protocol v1.
 *
 * product_id and device_id are non-owning views whose backing storage must outlive
 * this object. All builders write into a caller-provided TopicBuf (or return a
 * TopicBuf by value) without heap allocation.
 */
class IotTopics {
public:
    constexpr IotTopics(etl::string_view product_id,
                        etl::string_view device_id,
                        TopicStyle style = TopicStyle::Short) noexcept
        : product_id_(product_id), device_id_(device_id), style_(style)
    {
    }

    TopicStyle style() const noexcept { return style_; }
    etl::string_view product_id() const noexcept { return product_id_; }
    etl::string_view device_id() const noexcept { return device_id_; }

    TopicBuf status_publish() const noexcept
    {
        return pick(short_topic::kStatus, full_suffix::kStatus);
    }

    TopicBuf telemetry_publish() const noexcept
    {
        return pick(short_topic::kTelemetry, full_suffix::kTelemetry);
    }

    TopicBuf events_post() const noexcept
    {
        return pick(short_topic::kEvents, full_suffix::kEvents);
    }

    TopicBuf attributes_report() const noexcept
    {
        return pick(short_topic::kAttributesReport, full_suffix::kAttributesReport);
    }

    TopicBuf attributes_request() const noexcept
    {
        return pick(short_topic::kAttributesRequest, full_suffix::kAttributesRequest);
    }

    TopicBuf rpc_response() const noexcept
    {
        return pick(short_topic::kRpcResponse, full_suffix::kRpcResponse);
    }

    TopicBuf logs_report() const noexcept
    {
        return pick(short_topic::kLogs, full_suffix::kLogs);
    }

    TopicBuf ntp_request() const noexcept
    {
        return pick(short_topic::kNtpRequest, full_suffix::kNtpRequest);
    }

    TopicBuf downstream_subscribe() const noexcept
    {
        if (style_ == TopicStyle::Short) {
            return make_short(short_topic::kDownstream);
        }
        return make_full("/down/#");
    }

    /// True for device->server topics (ignore when subscribed to short `v1/me/#`).
    static bool is_uplink(etl::string_view topic) noexcept
    {
        if (topic.find(full_suffix::kUpSegment) != etl::string_view::npos) {
            return true;
        }
        return topic == short_topic::kStatus || topic == short_topic::kTelemetry ||
               topic == short_topic::kEvents || topic == short_topic::kAttributesReport ||
               topic == short_topic::kAttributesRequest || topic == short_topic::kRpcResponse ||
               topic == short_topic::kRpcClientRequest || topic == short_topic::kNtpRequest ||
               topic == short_topic::kOtaVersion || topic == short_topic::kOtaQuery ||
               topic == short_topic::kOtaProgress || topic == short_topic::kLogs;
    }

    static bool is_rpc_request(etl::string_view topic) noexcept
    {
        return topic == short_topic::kRpcRequest || ends_with(topic, full_suffix::kRpcRequest);
    }

    static bool is_attribute_update(etl::string_view topic) noexcept
    {
        return topic == short_topic::kAttributesUpdate ||
               ends_with(topic, full_suffix::kAttributesUpdate);
    }

    static bool is_attribute_response(etl::string_view topic) noexcept
    {
        return topic == short_topic::kAttributesResponse ||
               ends_with(topic, full_suffix::kAttributesResponse);
    }

    static bool is_ntp_response(etl::string_view topic) noexcept
    {
        return topic == short_topic::kNtpResponse || ends_with(topic, full_suffix::kNtpResponse);
    }

    static bool is_ota_update(etl::string_view topic) noexcept
    {
        return topic == short_topic::kOtaUpdate || ends_with(topic, full_suffix::kOtaUpdate);
    }

    static bool is_ota_cancel(etl::string_view topic) noexcept
    {
        return topic == short_topic::kOtaCancel || ends_with(topic, full_suffix::kOtaCancel);
    }

private:
    static bool ends_with(etl::string_view s, etl::string_view suffix) noexcept
    {
        return s.size() >= suffix.size() &&
               s.substr(s.size() - suffix.size()) == suffix;
    }

    static TopicBuf make_short(etl::string_view s) noexcept
    {
        TopicBuf out;
        if (s.size() <= out.max_size()) {
            out.assign(s.data(), s.size());
        }
        return out;
    }

    TopicBuf make_full(etl::string_view suffix) const noexcept
    {
        // "iot/v1/" (7) + product + "/" (1) + device + suffix
        TopicBuf out;
        const size_t total = 7u + product_id_.size() + 1u + device_id_.size() + suffix.size();
        if (total > out.max_size()) {
            return out; // empty on overflow
        }
        out.append("iot/v1/");
        out.append(product_id_.data(), product_id_.size());
        out.push_back('/');
        out.append(device_id_.data(), device_id_.size());
        out.append(suffix.data(), suffix.size());
        return out;
    }

    TopicBuf pick(etl::string_view short_t, etl::string_view full_suf) const noexcept
    {
        return style_ == TopicStyle::Short ? make_short(short_t) : make_full(full_suf);
    }

    etl::string_view product_id_;
    etl::string_view device_id_;
    TopicStyle       style_;
};

} // namespace cogitor::iot

#endif // IOT_IOT_TOPICS_H
