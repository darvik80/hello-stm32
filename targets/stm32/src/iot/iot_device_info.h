#ifndef IOT_IOT_DEVICE_INFO_H
#define IOT_IOT_DEVICE_INFO_H

#include "etl/string_view.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

/// Static device metadata reported to Cogitor IoT Platform on connect.
struct DeviceInfoData {
    etl::string_view version  = "0.1.0";
    etl::string_view model    = "STM32F407VET6";
    etl::string_view app_name = "hello-stm32f4";
    etl::string_view vendor   = "cogitor";
    etl::string_view protocol = "iot/v1";
    etl::string_view chip     = "STM32F407";
};

/// Format reported attributes JSON into @p buf. Returns view (empty on overflow).
etl::string_view format_device_info_json(char* buf,
                                         size_t cap,
                                         const DeviceInfoData& info,
                                         etl::string_view product_id,
                                         etl::string_view device_id) noexcept;

/// Publish reported attributes and request desired attributes (called after connect).
MqttStatus publish_device_info_and_request_desired(IotClient& iot,
                                                   const DeviceInfoData& info) noexcept;

/// Register the built-in `reboot` RPC method.
/// On invocation, sends code=0 "rebooting" and calls @p reboot_fn (e.g. NVIC_SystemReset).
bool register_reboot_rpc(IotClient& iot, void (*reboot_fn)()) noexcept;

} // namespace cogitor::iot

#endif // IOT_IOT_DEVICE_INFO_H
