#ifndef BOARD_DEVICE_SECRETS_H
#define BOARD_DEVICE_SECRETS_H

#include <cstddef>
#include <cstdint>

/**
 * @brief Wi-Fi and Cogitor IoT credentials kept in Flash, outside the firmware image.
 *
 * The block lives in the first 4 KiB of Flash Sector 7 (0x08060000); the log
 * records of FlashConfig use the rest of that sector. The firmware image
 * carries no credentials: tools/provision_secrets.ps1 writes the block with
 * OpenOCD after the image is flashed. A device without a valid block reports
 * provisioned() == false and does not join Wi-Fi or the IoT platform.
 *
 * Block layout (402 bytes, little-endian, packed, string fields NUL-terminated):
 *   0    u32  magic     0x31434553 (bytes "SEC1")
 *   4    u8   version   1
 *   5    u8   reserved[3]
 *   8    char wifi_ssid[33]
 *   41   char wifi_pass[65]
 *   106  char iot_host[65]
 *   171  char iot_product[65]
 *   236  char iot_device[65]
 *   301  char iot_token[97]
 *   398  u32  crc32     CRC-32 (IEEE 802.3, zlib) over bytes 0..397
 */
namespace DeviceSecrets {

constexpr uint32_t kAddress   = 0x08060000u;   ///< Flash Sector 7 start
constexpr uint32_t kAreaBytes = 4096u;         ///< bytes reserved for the block
constexpr uint32_t kMagic     = 0x31434553u;   ///< "SEC1" in memory order
constexpr uint8_t  kVersion   = 1u;

struct __attribute__((packed)) Blob {
    uint32_t magic;
    uint8_t  version;
    uint8_t  reserved[3];
    char     wifi_ssid[33];
    char     wifi_pass[65];
    char     iot_host[65];
    char     iot_product[65];
    char     iot_device[65];
    char     iot_token[97];
    uint32_t crc32;
};
static_assert(sizeof(Blob) == 402u, "DeviceSecrets::Blob layout is fixed by the provisioning tool");

/** @brief Credentials as NUL-terminated strings; empty strings when not provisioned. */
struct Values {
    const char* wifi_ssid;
    const char* wifi_pass;
    const char* iot_host;
    const char* iot_product;
    const char* iot_device;
    const char* iot_token;
    bool        provisioned;
};

/**
 * @brief Validate the Flash block (magic, version, CRC, NUL termination) and return it.
 *
 * Reads Flash directly on every call, so it is safe during static initialisation.
 */
Values get() noexcept;

/** @brief CRC-32 (IEEE 802.3, reflected, as used by zlib) over @p len bytes. */
uint32_t crc32(const uint8_t* data, size_t len) noexcept;

} // namespace DeviceSecrets

#endif // BOARD_DEVICE_SECRETS_H
