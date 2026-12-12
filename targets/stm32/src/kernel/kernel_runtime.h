#ifndef KERNEL_KERNEL_RUNTIME_H
#define KERNEL_KERNEL_RUNTIME_H

/**
 * @file kernel_runtime.h
 * @brief Assembles the STM32 microkernel: KernelApi tables (incl. the operator console),
 *        EventLoop, NetMux, ModuleLoader (ABI 4, zero baked-in applets), CryptoApi.
 */

#include <cstdint>

#include "kernel/event_loop.h"
#include "kernel/kernel_api.h"
#include "kernel/module_loader.h"
#include "kernel/net_mux.h"
#include "kernel/rtos.h"

class Led;

namespace kernel {

struct BoardCallbacks {
    void     (*reboot)(uint32_t delay_ms)       = nullptr;
    void     (*metrics)(KernelMetrics* out)     = nullptr;
    void     (*ccm_metrics)(KernelCcmMetrics* out) = nullptr;
    const char* (*wifi_ssid)()                  = nullptr;
    const char* (*wifi_pass)()                  = nullptr;
    const char* (*upload_token)()               = nullptr;
    const char* (*iot_host)()                   = nullptr;
    const char* (*iot_product)()                = nullptr;
    const char* (*iot_device)()                 = nullptr;
    const char* (*iot_token)()                  = nullptr;
    int         (*iot_dtls)()                   = nullptr;
    Led*        web_led                         = nullptr;
    kernel::rtos::Event* app_wake               = nullptr;
};

/** @brief Initialize all microkernel subsystems and bind KernelApi. Call once before starting TProcApp. */
void init_runtime(const BoardCallbacks& cb, NetDriver& net_driver) noexcept;

/** @brief Root KernelApi table passed to every ABI 4 applet's init(). */
const KernelApi* api() noexcept;

EventLoop&    event_loop() noexcept;
NetMux&       net_mux() noexcept;
ModuleLoader& module_loader() noexcept;
/**
 * @brief Load applets listed in /flash/apps/autostart.txt (default uart,http,store,site,iot).
 *        In safe mode (see boot_guard.h) loads only the recovery set uart,http,store and
 *        leaves autostart.txt untouched.
 */
void load_autostart() noexcept;

/** @brief Save currently running applets to /flash/apps/autostart.txt. */
bool save_autostart() noexcept;

/** @brief Serialize all applet states as JSON object {"http":"running",...} into @p out. */
size_t format_apps_json(char* out, size_t cap) noexcept;

} // namespace kernel

#endif
