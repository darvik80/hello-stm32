#include "board/device_secrets.h"

#include <cstddef>

namespace DeviceSecrets {

namespace {

bool terminated(const char* field, size_t cap) noexcept
{
    for (size_t i = 0; i < cap; ++i) {
        if (field[i] == '\0') return true;
    }
    return false;
}

} // namespace

uint32_t crc32(const uint8_t* data, size_t len) noexcept
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (uint32_t k = 0; k < 8u; ++k) {
            crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
        }
    }
    return ~crc;
}

Values get() noexcept
{
    Values v{"", "", "", "", "", "", false};

    const Blob* b = reinterpret_cast<const Blob*>(kAddress);
    if (b->magic != kMagic || b->version != kVersion) {
        return v;   // erased or foreign data
    }
    if (crc32(reinterpret_cast<const uint8_t*>(b), sizeof(Blob) - sizeof(uint32_t)) != b->crc32) {
        return v;
    }
    if (!terminated(b->wifi_ssid, sizeof b->wifi_ssid) ||
        !terminated(b->wifi_pass, sizeof b->wifi_pass) ||
        !terminated(b->iot_host, sizeof b->iot_host) ||
        !terminated(b->iot_product, sizeof b->iot_product) ||
        !terminated(b->iot_device, sizeof b->iot_device) ||
        !terminated(b->iot_token, sizeof b->iot_token)) {
        return v;
    }

    v.wifi_ssid   = b->wifi_ssid;
    v.wifi_pass   = b->wifi_pass;
    v.iot_host    = b->iot_host;
    v.iot_product = b->iot_product;
    v.iot_device  = b->iot_device;
    v.iot_token   = b->iot_token;
    v.provisioned = true;
    return v;
}

} // namespace DeviceSecrets
