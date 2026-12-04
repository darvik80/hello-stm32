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
// Transport is not a build-time choice. The iot.app applet binds to whichever of
// the coap.app / mqtt.app applets is running (see iot_applet.cpp). Stopping one
// starts the other at run time.
//
//------------------------------------------------------------------------------

// CoAP security, reported to iot.app through the kernel config (iot_dtls):
// 1 = DTLS 1.2 PSK (coaps, :5684), 0 = plain UDP (coap, :5683).
#ifndef IOT_COAP_DTLS_VALUE
#define IOT_COAP_DTLS_VALUE 1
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

} // namespace cogitor::iot

#endif // IOT_IOT_CONFIG_H