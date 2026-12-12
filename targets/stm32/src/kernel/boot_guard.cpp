#include "kernel/boot_guard.h"

#include <cstdio>
#include <cstring>

#include "kernel/boot_policy.h"
#include "log.h"
#include "stm32f4xx.h"

namespace kernel::boot_guard {

namespace {

// Backup SRAM is in the backup domain: writes need PWR->CR.DBP and the BKPSRAM clock.
volatile boot_policy::Record* const g_rec =
    reinterpret_cast<volatile boot_policy::Record*>(BKPSRAM_BASE);

bool g_safe      = false;
bool g_skip_uart = false;

boot_policy::Record load() noexcept
{
    boot_policy::Record r{};
    r.magic           = g_rec->magic;
    r.unhealthy_boots = g_rec->unhealthy_boots;
    r.safe_mode       = g_rec->safe_mode;
    r.uart_loading    = g_rec->uart_loading;
    return r;
}

void store(const boot_policy::Record& r) noexcept
{
    g_rec->unhealthy_boots = r.unhealthy_boots;
    g_rec->safe_mode       = r.safe_mode;
    g_rec->uart_loading    = r.uart_loading;
    g_rec->magic           = r.magic;  // magic last: a torn write leaves the record invalid
}

} // namespace

bool begin() noexcept
{
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    PWR->CR      |= PWR_CR_DBP;
    RCC->AHB1ENR |= RCC_AHB1ENR_BKPSRAMEN;
    (void)RCC->AHB1ENR;  // read back so the clock is running before the first access

    boot_policy::Record r = load();
    g_safe = boot_policy::on_boot(r, &g_skip_uart);
    store(r);

    if (g_skip_uart) {
        LOG_WARN("boot", "previous boot crashed in uart.app init: skipping uart this boot");
    }
    if (g_safe) {
        LOG_WARN("boot", "SAFE MODE after %lu unhealthy boots: recovery applets only (!BOOT normal to exit)",
                 static_cast<unsigned long>(r.unhealthy_boots));
    } else {
        LOG_INFO("boot", "boot %lu (unhealthy until %lu s uptime)",
                 static_cast<unsigned long>(r.unhealthy_boots),
                 static_cast<unsigned long>(boot_policy::kHealthyMs / 1000u));
    }
    return g_safe;
}

bool safe_mode() noexcept
{
    return g_safe;
}

bool skip_uart() noexcept
{
    return g_skip_uart;
}

void uart_load_begin() noexcept
{
    boot_policy::Record r = load();
    boot_policy::set_uart_loading(r, true);
    store(r);
}

void uart_load_end() noexcept
{
    boot_policy::Record r = load();
    boot_policy::set_uart_loading(r, false);
    store(r);
}

void mark_healthy() noexcept
{
    boot_policy::Record r = load();
    boot_policy::on_healthy(r);
    store(r);
}

bool command(const char* arg, char* out, size_t cap) noexcept
{
    if (!out || cap == 0) return false;

    if (!arg || *arg == '\0') {
        const boot_policy::Record r = load();
        std::snprintf(out, cap, "running=%s sticky=%lu unhealthy=%lu",
                      g_safe ? "safe" : "normal",
                      static_cast<unsigned long>(r.safe_mode),
                      static_cast<unsigned long>(r.unhealthy_boots));
        return true;
    }

    boot_policy::Record r = load();
    if (std::strcmp(arg, "normal") == 0) {
        boot_policy::set_safe_mode(r, false);
    } else if (std::strcmp(arg, "safe") == 0) {
        boot_policy::set_safe_mode(r, true);
    } else {
        std::snprintf(out, cap, "usage: !BOOT [normal|safe]");
        return false;
    }
    store(r);
    std::snprintf(out, cap, "%s on next reset (send !REBOOT)",
                  r.safe_mode ? "safe mode" : "normal mode");
    return true;
}

} // namespace kernel::boot_guard
