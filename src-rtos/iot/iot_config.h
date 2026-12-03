#ifndef IOT_IOT_CONFIG_H
#define IOT_IOT_CONFIG_H

#include <cstdint>

#include "board/device_secrets.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

//------------------------------------------------------------------------------
// Build-time Cogitor IoT Platform configuration.
//
// Credentials (IoT host, product, device, token) are not compile-time values: they
// come from the provisioned Flash block (board/device_secrets.h). Only protocol
// settings are defined here; the firmware image contains no secrets.
//
// Transport selection: define IOT_TRANSPORT to IOT_TRANSPORT_MQTT (default)
// or IOT_TRANSPORT_COAP (CoAP RFC 7252 + Observe RFC 7641, over DTLS 1.2 PSK
// by default, or plain UDP when IOT_COAP_DTLS_VALUE is 0).
//------------------------------------------------------------------------------

#define IOT_TRANSPORT_MQTT 1
#define IOT_TRANSPORT_COAP 2

#ifndef IOT_TRANSPORT
#define IOT_TRANSPORT IOT_TRANSPORT_MQTT
#endif

#ifndef IOT_PORT_VALUE
#define IOT_PORT_VALUE 1883
#endif
// CoAP security: 1 = DTLS 1.2 PSK (coaps, :5684), 0 = plain UDP (coap, :5683).
#ifndef IOT_COAP_DTLS_VALUE
#define IOT_COAP_DTLS_VALUE 1
#endif
#ifndef IOT_COAP_PORT_VALUE
#define IOT_COAP_PORT_VALUE (IOT_COAP_DTLS_VALUE ? 5684 : 5683)
#endif
#ifndef IOT_TLS_VALUE
#define IOT_TLS_VALUE 0
#endif
#ifndef IOT_TOPIC_SHORT_VALUE
#define IOT_TOPIC_SHORT_VALUE 1
#endif
#ifndef IOT_LOG_UPLOAD_VALUE
#define IOT_LOG_UPLOAD_VALUE 0
#endif

constexpr bool kIotUseTls    = (IOT_TLS_VALUE != 0);
constexpr bool kIotLogUpload = (IOT_LOG_UPLOAD_VALUE != 0);

// Connection settings for the IoT client. Host, product, device and token come
// from the provisioned Flash block; an unprovisioned device gets empty strings
// and the IoT process stays idle.
inline IotConfig make_iot_config() noexcept
{
    const DeviceSecrets::Values s = DeviceSecrets::get();
    return IotConfig{
        etl::string_view(s.iot_host),
#if IOT_TRANSPORT == IOT_TRANSPORT_COAP
        static_cast<uint16_t>(IOT_COAP_PORT_VALUE),
#else
        static_cast<uint16_t>(IOT_PORT_VALUE),
#endif
        etl::string_view(s.iot_product),
        etl::string_view(s.iot_device),
        etl::string_view(s.iot_token),
        (IOT_TOPIC_SHORT_VALUE != 0) ? TopicStyle::Short : TopicStyle::Full,
        60
    };
}

} // namespace cogitor::iot

#endif // IOT_IOT_CONFIG_H