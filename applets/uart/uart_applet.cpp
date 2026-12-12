/**
 * @file uart_applet.cpp
 * @brief Applet "uart" (ABI 4): operator console. Line protocol (!PING, !LS, !PUT, !APPS,
 *        !START, !BOOT, !WIFI, !REBOOT, ...) over USART2 and the SWD bridge.
 *
 * The protocol itself is kernel::UartLoader (targets/stm32/src/kernel/uart_loader.cpp, linked in
 * through EXTRA_SOURCES). This file only binds it to KernelApi: console bytes, file
 * system, applet manager, boot control and a 10 ms poll of the receive buffers.
 *
 * Needs the console table of the firmware (KernelApi::console, appended in ABI 4).
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "applet_util.h"
#include "kernel/kernel_api.h"
#include "kernel/uart_loader.h"

namespace {

constexpr uint32_t kPollMs   = 10u;   ///< Receive drain period. The 512-byte RX ring fills in ~40 ms at 115200 baud.
constexpr uint32_t kRebootMs = 100u;  ///< Gives the !OK reply time to leave before the reset.
constexpr char     kSelf[]   = "uart";

const KernelApi*        g_k          = nullptr;
const KernelConsoleApi* g_console    = nullptr;
KernelTimerId           g_poll_timer = 0;

// The loader is built in place: applets get no static constructors.
alignas(8) unsigned char g_loader_mem[sizeof(kernel::UartLoader)];
kernel::UartLoader*      g_loader = nullptr;

// Copy of the kernel applet table with one change: the console may not unload itself.
// `!STOP uart` would free this image from inside its own timer callback.
KernelAppletApi g_applet{};
const KernelAppletApi* g_kernel_applet = nullptr;

int guarded_unload(const char* name, char* err, uint32_t cap)
{
    if (name && std::strcmp(name, kSelf) == 0) {
        if (err && cap > 0) {
            applet_util::Text t(err, cap);
            t.add("uart cannot stop itself; stop it over RPC or reboot");
        }
        return 0;
    }
    return g_kernel_applet->unload(name, err, cap);
}

void tx_hook(const char* data, size_t len, void*)
{
    g_console->write(data, static_cast<uint32_t>(len));
}

void mute_hook(bool quiet, void*)
{
    g_console->set_mute(quiet ? 1 : 0);
}

void reboot_hook(void*)
{
    g_k->sys->reboot(kRebootMs);
}

bool boot_hook(const char* arg, char* out, size_t cap, void*)
{
    return g_console->boot_command(arg, out, static_cast<uint32_t>(cap)) != 0;
}

void add_int(applet_util::Text& t, int32_t v) noexcept
{
    if (v < 0) {
        t.add("-");
        t.add_uint(static_cast<uint32_t>(-(v + 1)) + 1u);
    } else {
        t.add_uint(static_cast<uint32_t>(v));
    }
}

bool wifi_hook(const char* arg, char* out, size_t cap, void*)
{
    const KernelNetCtlApi* nc = g_k ? g_k->netctl : nullptr;
    if (!nc || !out || cap == 0) return false;

    const char* cmd = (arg && *arg) ? arg : "status";
    const bool want_connect    = std::strcmp(cmd, "connect") == 0;
    const bool want_disconnect = std::strcmp(cmd, "disconnect") == 0;
    if (!want_connect && !want_disconnect && std::strcmp(cmd, "status") != 0) {
        applet_util::Text t(out, cap);
        t.add("usage: !WIFI [status|connect|disconnect]\n");
        return false;
    }
    if (want_connect && nc->wifi_connect() == 0) {
        applet_util::Text t(out, cap);
        t.add("wifi connect failed\n");
        return false;
    }
    if (want_disconnect && nc->wifi_disconnect() == 0) {
        applet_util::Text t(out, cap);
        t.add("wifi disconnect failed\n");
        return false;
    }

    KernelNetCtlStatus s{};
    if (!nc->status(&s)) {
        applet_util::Text t(out, cap);
        t.add("status unavailable\n");
        return false;
    }

    applet_util::Text t(out, cap);
    t.add("!OK ready=").add_uint(s.ready)
     .add(" wifi=").add(s.associated ? "up" : "down")
     .add(" ssid=\"").add(reinterpret_cast<const char*>(s.ssid)).add("\"")
     .add(" rssi=");
    add_int(t, s.rssi);
    t.add(" ip=").add(reinterpret_cast<const char*>(s.ip))
     .add(" baud=").add_uint(s.baud)
     .add(" seq=").add_uint(s.tx_frames).add("/").add_uint(s.rx_frames)
     .add(" err=").add_uint(s.crc_errors)
     .add("\n");
    return t.ok();
}

void poll(void*)
{
    uint8_t buf[64];
    for (;;) {
        const uint32_t n = g_console->read(buf, sizeof buf);
        if (n == 0) break;
        g_loader->feed(buf, n);
    }
}

int mod_init(const KernelApi* k)
{
    if (!k || !k->console || !k->loop || !k->sys || !k->fs || !k->applet) return -1;

    g_k        = k;
    g_console  = k->console;
    g_kernel_applet = k->applet;
    g_applet   = *k->applet;
    g_applet.unload = guarded_unload;

    g_loader = new (g_loader_mem) kernel::UartLoader();
    kernel::UartLoader::Hooks h{};
    h.tx        = tx_hook;
    h.set_quiet = mute_hook;
    h.reboot    = reboot_hook;
    h.boot      = boot_hook;
    h.wifi      = k->netctl ? wifi_hook : nullptr;
    h.fs        = k->fs;
    h.applet    = &g_applet;
    g_loader->set_hooks(h);

    g_poll_timer = k->loop->timer_add(kPollMs, 1, poll, nullptr);
    if (g_poll_timer <= 0) return -2;
    return 0;
}

void mod_deinit()
{
    if (g_k && g_poll_timer > 0) g_k->loop->timer_cancel(g_poll_timer);
    g_poll_timer = 0;

    if (g_loader && g_loader->transfer_active()) {
        // Abort a half-written upload so no partial file stays open.
        static constexpr char kAbort[] = "!ABORT\n";
        g_loader->feed(reinterpret_cast<const uint8_t*>(kAbort), sizeof kAbort - 1);
    }
    if (g_console) g_console->set_mute(0);

    g_loader        = nullptr;
    g_console       = nullptr;
    g_kernel_applet = nullptr;
    g_k             = nullptr;
}

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    kSelf,
    KERNEL_VERSION(1, 0, 0),
    nullptr,
    0,
    mod_init,
    mod_deinit,
    nullptr,
};
