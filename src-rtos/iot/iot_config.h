#ifndef IOT_IOT_CONFIG_H
#define IOT_IOT_CONFIG_H

#include <cstdint>

#include "iot/iot_client.h"

namespace cogitor::iot {

//------------------------------------------------------------------------------
// Build-time Cogitor IoT Platform configuration.
//
// Real credentials are injected out-of-band via CMakeUserPresets.json / .env / -D
// (see CMakeLists.txt) and never committed to the repository.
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

#ifndef IOT_HOST_STRING
#define IOT_HOST_STRING ""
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
#ifndef IOT_PRODUCT_STRING
#define IOT_PRODUCT_STRING ""
#endif
#ifndef IOT_DEVICE_STRING
#define IOT_DEVICE_STRING ""
#endif
#ifndef IOT_TOKEN_STRING
#define IOT_TOKEN_STRING ""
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

constexpr IotConfig make_iot_config() noexcept
{
    return IotConfig{
        etl::string_view(IOT_HOST_STRING),
#if IOT_TRANSPORT == IOT_TRANSPORT_COAP
        static_cast<uint16_t>(IOT_COAP_PORT_VALUE),
#else
        static_cast<uint16_t>(IOT_PORT_VALUE),
#endif
        etl::string_view(IOT_PRODUCT_STRING),
        etl::string_view(IOT_DEVICE_STRING),
        etl::string_view(IOT_TOKEN_STRING),
        (IOT_TOPIC_SHORT_VALUE != 0) ? TopicStyle::Short : TopicStyle::Full,
        60
    };
}

} // namespace cogitor::iot

#endif // IOT_IOT_CONFIG_H
