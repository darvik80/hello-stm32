#include "iot/iot_device_info.h"
#include "iot/iot_json.h"

namespace cogitor::iot {

etl::string_view format_device_info_json(char* buf,
                                         size_t cap,
                                         const DeviceInfoData& info,
                                         etl::string_view product_id,
                                         etl::string_view device_id) noexcept
{
    JsonWriter w(buf, cap);
    w.begin_object();
    w.kv_str("version", info.version);
    w.kv_str("model", info.model);
    w.kv_str("appName", info.app_name);
    w.kv_str("vendor", info.vendor);
    w.kv_str("protocol", info.protocol);
    w.kv_str("productId", product_id);
    w.kv_str("deviceId", device_id);
    w.kv_str("chip", info.chip);
    w.end_object();
    return w.ok() ? w.view() : etl::string_view();
}

MqttStatus publish_device_info_and_request_desired(IotClient& iot,
                                                   const DeviceInfoData& info) noexcept
{
    char buf[320];
    const etl::string_view json = format_device_info_json(
        buf, sizeof buf, info, iot.topics().product_id(), iot.topics().device_id());
    if (json.empty()) return MqttStatus::PacketTooLarge;

    const MqttStatus st = iot.publish_attributes(json, Mqtt5Qos::AtLeastOnce);
    if (st != MqttStatus::Ok) return st;

    return iot.request_attributes(false, true, Mqtt5Qos::AtLeastOnce);
}

namespace {

void on_reboot_rpc(IotClient& iot,
                   etl::string_view request_id,
                   const RpcParams&,
                   void* ctx)
{
    iot.respond_rpc(request_id, 0, "rebooting", {}, Mqtt5Qos::AtLeastOnce);
    auto fn = reinterpret_cast<void (*)()>(ctx);
    if (fn) fn();
}

} // namespace

bool register_reboot_rpc(IotClient& iot, void (*reboot_fn)()) noexcept
{
    return iot.rpc().add("reboot",
                         on_reboot_rpc,
                         reinterpret_cast<void*>(reboot_fn),
                         "Reboot the device");
}

} // namespace cogitor::iot
