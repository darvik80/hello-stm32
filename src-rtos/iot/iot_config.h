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
//------------------------------------------------------------------------------

#ifndef IOT_HOST_STRING
#define IOT_HOST_STRING ""
#endif
#ifndef IOT_PORT_VALUE
#define IOT_PORT_VALUE 1883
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
        static_cast<uint16_t>(IOT_PORT_VALUE),
        etl::string_view(IOT_PRODUCT_STRING),
        etl::string_view(IOT_DEVICE_STRING),
        etl::string_view(IOT_TOKEN_STRING),
        (IOT_TOPIC_SHORT_VALUE != 0) ? TopicStyle::Short : TopicStyle::Full,
        60
    };
}

} // namespace cogitor::iot

#endif // IOT_IOT_CONFIG_H
