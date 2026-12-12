#ifndef BOARD_FLASH_CONFIG_H
#define BOARD_FLASH_CONFIG_H

#include <cstdint>

#include "log.h"

/**
 * @brief Persistent device settings stored in STM32F407 Flash Sector 7 (0x08060000, 128 KiB).
 *
 * The first 4 KiB of the sector hold the DeviceSecrets block (Wi-Fi and IoT
 * credentials, see board/device_secrets.h); the log starts after it. Each save()
 * appends to the first erased slot (0xFFFFFFFF), so normal writes take tens of
 * microseconds and do not stall the MCU. When the log is full the sector is erased
 * and the secrets block is restored, so provisioned credentials survive.
 */
struct DeviceConfig {
    bool     logs_enabled = false;
    LogLevel log_level    = LogLevel::Info;

    bool operator==(const DeviceConfig& o) const noexcept
    {
        return logs_enabled == o.logs_enabled && log_level == o.log_level;
    }
    bool operator!=(const DeviceConfig& o) const noexcept { return !(*this == o); }
};

namespace FlashConfig {

/**
 * @brief Load the latest valid config from Flash Sector 7.
 * @return true if a valid record was found, false if the sector is empty/uninitialized.
 */
bool load(DeviceConfig& out) noexcept;

/**
 * @brief Persist @p cfg to Flash Sector 7 (no-op if unchanged from the latest record).
 * @return true on success (including no-op), false on flash write/erase error.
 */
bool save(const DeviceConfig& cfg) noexcept;

} // namespace FlashConfig

#endif // BOARD_FLASH_CONFIG_H
