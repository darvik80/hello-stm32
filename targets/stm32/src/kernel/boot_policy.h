#ifndef KERNEL_BOOT_POLICY_H
#define KERNEL_BOOT_POLICY_H

/**
 * @file boot_policy.h
 * @brief Boot-loop breaker: pure decision logic (no hardware, host-testable).
 *
 * The record lives in backup SRAM (see boot_guard.cpp), so it survives system and
 * watchdog resets. Every boot counts as unhealthy until the application loop has
 * run for kHealthyMs. After kMaxUnhealthyBoots unhealthy boots in a row the device
 * enters sticky safe mode: only the recovery applets are loaded and autostart.txt
 * is left untouched. Safe mode is left only by an explicit `!BOOT normal`.
 */

#include <cstdint>

namespace kernel::boot_policy {

constexpr uint32_t kMagic             = 0x424F4F32u;  ///< "BOO2"
constexpr uint32_t kMaxUnhealthyBoots = 3u;           ///< Unhealthy boots tolerated before safe mode.
constexpr uint32_t kHealthyMs         = 60000u;       ///< Uptime that marks a boot as healthy.

struct Record {
    uint32_t magic;            ///< kMagic when the record is valid.
    uint32_t unhealthy_boots;  ///< Boots since the last healthy run.
    uint32_t safe_mode;        ///< 1 = sticky safe mode.
    uint32_t uart_loading;     ///< 1 while uart.app is loading; if still 1 on reset, skip uart once.
};

/** @brief Reset the record when its magic is missing (cold power-up or corrupted RAM). */
inline void normalize(Record& r) noexcept
{
    if (r.magic != kMagic) {
        r.magic            = kMagic;
        r.unhealthy_boots  = 0;
        r.safe_mode        = 0;
        r.uart_loading     = 0;
    }
}

/**
 * @brief Account for one reset. Returns true when this boot must run in safe mode.
 *
 * Enters sticky safe mode on the boot after kMaxUnhealthyBoots unhealthy boots.
 * If @p r.uart_loading was left set by a crash during uart.app init, clears it
 * and sets @p *skip_uart = true so this boot skips uart.app (leaving HTTP store up).
 */
inline bool on_boot(Record& r, bool* skip_uart = nullptr) noexcept
{
    normalize(r);
    const bool crashed_in_uart = (r.uart_loading != 0);
    r.uart_loading = 0;
    if (skip_uart) *skip_uart = crashed_in_uart;

    if (r.safe_mode == 0 && r.unhealthy_boots >= kMaxUnhealthyBoots) {
        r.safe_mode = 1;
    }
    if (r.unhealthy_boots < 0xFFFFu) {
        ++r.unhealthy_boots;
    }
    return r.safe_mode != 0;
}

/** @brief Mark the start/end of uart.app loading in BKPSRAM. */
inline void set_uart_loading(Record& r, bool loading) noexcept
{
    normalize(r);
    r.uart_loading = loading ? 1u : 0u;
}

/** @brief The running system reached kHealthyMs of uptime: forget the failed boots. */
inline void on_healthy(Record& r) noexcept
{
    normalize(r);
    r.unhealthy_boots = 0;
}

/** @brief Set or clear sticky safe mode (takes effect on the next reset). */
inline void set_safe_mode(Record& r, bool on) noexcept
{
    normalize(r);
    r.safe_mode       = on ? 1u : 0u;
    r.unhealthy_boots = 0;
}

} // namespace kernel::boot_policy

#endif
