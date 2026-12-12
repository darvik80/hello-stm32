#ifndef KERNEL_BOOT_GUARD_H
#define KERNEL_BOOT_GUARD_H

/**
 * @file boot_guard.h
 * @brief Hardware binding of the boot-loop breaker (see boot_policy.h).
 *
 * The record is kept in backup SRAM (0x40024000, 4 KiB), which is not cleared by
 * system or watchdog resets. Only a power-up with VDD loss starts from scratch.
 */

#include <cstddef>

namespace kernel::boot_guard {

/**
 * @brief Account for this reset. Call once from main() before autostart.
 * @return true when this boot runs in safe mode.
 */
bool begin() noexcept;

/** @brief True when the current boot runs in safe mode. */
bool safe_mode() noexcept;

/** @brief True when the previous boot crashed while loading uart.app (skip uart this boot). */
bool skip_uart() noexcept;

/** @brief Mark in BKPSRAM that uart.app is about to load (cleared by uart_load_end). */
void uart_load_begin() noexcept;

/** @brief Clear the uart_loading flag after uart.app init returns. */
void uart_load_end() noexcept;

/** @brief Mark the running system as healthy (clears the unhealthy-boot counter). */
void mark_healthy() noexcept;

/**
 * @brief `!BOOT` UART command.
 *   arg empty   -> status:          "running=<safe|normal> sticky=<0|1> unhealthy=<n>"
 *   arg normal  -> leave safe mode on the next reset
 *   arg safe    -> enter safe mode on the next reset
 * @return false (with a reason in @p out) on an unknown argument.
 */
bool command(const char* arg, char* out, size_t cap) noexcept;

} // namespace kernel::boot_guard

#endif
