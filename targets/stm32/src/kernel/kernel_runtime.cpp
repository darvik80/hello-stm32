#include "kernel/kernel_runtime.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "board/board.h"
#include "kernel/boot_guard.h"
#include "kernel/kernel_crypto.h"
#include "led.h"
#include "log.h"
#include "stm32f4xx.h"
#include "storage/card_fs.h"
#include "storage/flash_fs.h"
#include "storage/lfs_volume.h"

// SWD RTT-like console bridge in main SRAM (accessible by OpenOCD AHB-AP without halting).
// Feeds the exact same UartLoader protocol as USART2 when PA3 RX is not wired.
extern "C" {
struct alignas(4) SwdLoaderBridge {
    uint32_t          magic;     // 0x4C445231 ("LDR1")
    uint32_t          cap;       // 512 (power of two)
    volatile uint32_t rx_head;   // written by host (OpenOCD)
    volatile uint32_t rx_tail;   // written by MCU
    volatile uint32_t tx_head;   // written by MCU
    volatile uint32_t tx_tail;   // written by host (OpenOCD)
    uint8_t           rx[512];
    uint8_t           tx[512];
};

__attribute__((used))
SwdLoaderBridge g_swd_loader_bridge = {0x4C445231u, 512u, 0u, 0u, 0u, 0u, {}, {}};
}

namespace kernel {

namespace {

void swd_tx_write(const char* d, size_t n) noexcept
{
    auto& b = g_swd_loader_bridge;
    const uint32_t mask = b.cap - 1u;
    for (size_t i = 0; i < n; ++i) {
        if (b.tx_head - b.tx_tail >= b.cap) break;
        b.tx[b.tx_head & mask] = static_cast<uint8_t>(d[i]);
        __DMB();
        b.tx_head = b.tx_head + 1u;
    }
}

size_t swd_rx_read(uint8_t* dst, size_t cap) noexcept
{
    auto& b = g_swd_loader_bridge;
    const uint32_t mask = b.cap - 1u;
    size_t n = 0;
    while (n < cap && b.rx_head != b.rx_tail) {
        __DMB();
        dst[n++] = b.rx[b.rx_tail & mask];
        b.rx_tail = b.rx_tail + 1u;
    }
    return n;
}

constexpr char kAppDir[]        = "apps/";
constexpr char kAppSuffix[]     = ".app";
constexpr char kAutostartPath[] = "apps/autostart.txt";
const char* const kDefaultApps[] = {"uart", "http", "store", "site", "iot"};
/// Recovery set for safe mode: console, HTTP upload path (store pulls in http) and iot so the
/// device stays reachable from the platform. Transports (coap/mqtt) are attached by iot itself.
const char* const kSafeApps[]    = {"uart", "http", "store", "iot"};

BoardCallbacks g_cb{};
kernel::rtos::Mutex g_fs_mutex;
uint8_t        g_suppress_autostart_save = 0;
uint32_t       g_irq_saved = 0;

CCMRAM_BSS EventLoop    g_loop;
CCMRAM_BSS NetMux       g_mux;
CCMRAM_BSS ModuleLoader g_loader;

KernelSysApi     g_sys_api{};
KernelLoopApi    g_loop_api{};
KernelLogApi     g_log_api{};
KernelHwApi      g_hw_api{};
KernelConfigApi  g_cfg_api{};
KernelFsApi      g_fs_api{};
KernelNetApi     g_net_api{};
KernelCryptoApi  g_crypto_api{};
KernelAppletApi  g_applet_api{};
KernelConsoleApi g_console_api{};
KernelNetCtlApi  g_netctl_api{};
KernelApi        g_root_api{};

NetDriver* g_net_driver = nullptr;

KernelLogSink   g_ext_log_sink = nullptr;
void*           g_ext_log_ctx  = nullptr;

uint32_t rtos_now_ms(void*)
{
    return kernel::rtos::ticks_ms();
}

void irq_lock(void*)
{
    g_irq_saved = __get_PRIMASK();
    __disable_irq();
}

void irq_unlock(void*)
{
    __set_PRIMASK(g_irq_saved);
}

void wake_app(void*)
{
    if (g_cb.app_wake) g_cb.app_wake->signal();
}

void wake_app_isr(void*)
{
    if (g_cb.app_wake) g_cb.app_wake->signal_isr();
}

LfsVolume* vol_of(KernelVolume v) noexcept
{
    if (v == KERNEL_VOL_FLASH) return flashfs::mounted() ? &flashfs::volume() : nullptr;
    if (v == KERNEL_VOL_CARD)  return cardfs::mounted()  ? &cardfs::volume()  : nullptr;
    return nullptr;
}

class FlashImageStore final : public ImageStore {
public:
    bool open(const char* name, uint32_t& total_size) override
    {
        g_fs_mutex.lock();
        if (!flashfs::mounted()) {
            g_fs_mutex.unlock();
            return false;
        }
        char path[sizeof(kAppDir) + APPLET_NAME_CAP + sizeof(kAppSuffix)];
        std::snprintf(path, sizeof path, "%s%s%s", kAppDir, name, kAppSuffix);
        if (!flashfs::volume().open_read(path, total_size)) {
            g_fs_mutex.unlock();
            return false;
        }
        return true;
    }

    bool read_at(uint32_t off, void* dst, uint32_t len) override
    {
        return flashfs::volume().read_at(off, dst, len) == static_cast<int>(len);
    }

    void close() override
    {
        flashfs::volume().close_read();
        g_fs_mutex.unlock();
    }
};

FlashImageStore g_image_store;

//--- KernelLogApi bridge ---

LogLevel to_log_level(KernelLogLevel l) noexcept
{
    switch (l) {
    case KERNEL_LOG_DEBUG: return LogLevel::Debug;
    case KERNEL_LOG_INFO:  return LogLevel::Info;
    case KERNEL_LOG_WARN:  return LogLevel::Warn;
    case KERNEL_LOG_ERROR: return LogLevel::Crit;
    }
    return LogLevel::Info;
}

KernelLogLevel from_log_level(LogLevel l) noexcept
{
    switch (l) {
    case LogLevel::Trace:
    case LogLevel::Debug: return KERNEL_LOG_DEBUG;
    case LogLevel::Info:  return KERNEL_LOG_INFO;
    case LogLevel::Warn:  return KERNEL_LOG_WARN;
    case LogLevel::Crit:
    case LogLevel::Off:   return KERNEL_LOG_ERROR;
    }
    return KERNEL_LOG_INFO;
}

void log_sink_trampoline(uint32_t ts_ms, LogLevel lvl, const char* mod, const char* msg)
{
    if (g_ext_log_sink) {
        g_ext_log_sink(ts_ms, from_log_level(lvl), mod, msg, g_ext_log_ctx);
    }
}

//--- KernelFsApi bridge ---

struct DirBridgeCtx {
    KernelDirCb cb;
    void*       ctx;
};

bool dir_bridge(const char* name, uint32_t size, bool is_dir, void* raw)
{
    auto* b = static_cast<DirBridgeCtx*>(raw);
    return b->cb(name, size, is_dir ? 1 : 0, b->ctx) != 0;
}

//--- KernelConsoleApi bridge: USART2 plus the SWD loader bridge ---

void console_write(const char* data, uint32_t len)
{
    uart_write(data, len);
    swd_tx_write(data, len);
}

uint32_t console_read(uint8_t* dst, uint32_t cap)
{
    const size_t from_uart = uart_read(dst, cap);
    const size_t from_swd  = swd_rx_read(dst + from_uart, cap - from_uart);
    return static_cast<uint32_t>(from_uart + from_swd);
}

void console_set_mute(int mute)
{
    Log::set_console_enabled(mute == 0);
}

int console_boot(const char* arg, char* out, uint32_t cap)
{
    return boot_guard::command(arg, out, cap) ? 1 : 0;
}

bool is_sep(char c) noexcept
{
    return c == '\n' || c == '\r' || c == ' ' || c == ',' || c == '\t';
}

} // namespace

void init_runtime(const BoardCallbacks& cb, NetDriver& net_driver) noexcept
{
    g_cb = cb;

    // 1. EventLoop
    EventLoop::Hooks lh{};
    lh.now_ms = rtos_now_ms;
    lh.lock   = irq_lock;
    lh.unlock = irq_unlock;
    lh.wake   = wake_app;
    g_loop.set_hooks(lh);

    // 2. NetMux
    g_net_driver = &net_driver;
    g_mux.set_driver(&net_driver);
    NetMux::bind_api(&g_mux, g_net_api);

    // 3. Sys API
    g_sys_api.now_ms   = []() -> uint32_t { return kernel::rtos::ticks_ms(); };
    g_sys_api.uptime_s = []() -> uint32_t { return kernel::rtos::ticks_ms() / 1000u; };
    g_sys_api.reboot   = [](uint32_t d) { if (g_cb.reboot) g_cb.reboot(d); };
    g_sys_api.alloc    = [](size_t n) -> void* { return std::malloc(n); };
    g_sys_api.free     = [](void* p) { std::free(p); };
    g_sys_api.metrics     = [](KernelMetrics* out) { if (g_cb.metrics && out) g_cb.metrics(out); };
    g_sys_api.ccm_metrics = [](KernelCcmMetrics* out) { if (g_cb.ccm_metrics && out) g_cb.ccm_metrics(out); };

    // 4. Loop API
    g_loop_api.timer_add    = [](uint32_t d, int r, KernelCallback fn, void* c) { return g_loop.timer_add(d, r != 0, fn, c); };
    g_loop_api.timer_cancel = [](KernelTimerId id) { g_loop.timer_cancel(id); };
    g_loop_api.post         = [](KernelCallback fn, void* c) { return g_loop.post(fn, c) ? 1 : 0; };
    g_loop_api.on_event     = [](KernelEvent e, KernelEventFn fn, void* c) { return g_loop.on_event(e, fn, c); };
    g_loop_api.off_event    = [](KernelEventSubId id) { g_loop.off_event(id); };

    // 5. Log API
    g_log_api.write = [](KernelLogLevel lvl, const char* tag, const char* msg) {
        Log::write(to_log_level(lvl), tag ? tag : "app", "%s", msg ? msg : "");
    };
    g_log_api.set_sink = [](KernelLogSink sink, KernelLogLevel min_l, void* ctx) {
        g_ext_log_sink = sink;
        g_ext_log_ctx  = ctx;
        Log::set_sink(sink ? log_sink_trampoline : nullptr, to_log_level(min_l));
    };
    g_log_api.level     = []() -> KernelLogLevel { return from_log_level(Log::level()); };
    g_log_api.set_level = [](KernelLogLevel l) { Log::set_level(to_log_level(l)); };

    // 6. HW API
    g_hw_api.led_get = [](uint8_t) -> int { return (g_cb.web_led && g_cb.web_led->on()) ? 1 : 0; };
    g_hw_api.led_set = [](uint8_t, int on) { if (g_cb.web_led) g_cb.web_led->set(on != 0); };
    g_hw_api.board_info = [](KernelBoardInfo* out) {
        if (!out) return;
        out->app_name = "hello-stm32f4";
        out->version  = "0.2.0";
        out->vendor   = "cogitor";
        out->model    = "STM32F407VET6";
        out->chip     = "STM32F407";
    };

    // 7. Config API
    g_cfg_api.wifi_ssid     = []() -> const char* { return g_cb.wifi_ssid     ? g_cb.wifi_ssid()     : ""; };
    g_cfg_api.wifi_pass     = []() -> const char* { return g_cb.wifi_pass     ? g_cb.wifi_pass()     : ""; };
    g_cfg_api.upload_token  = []() -> const char* { return g_cb.upload_token  ? g_cb.upload_token()  : ""; };
    g_cfg_api.iot_host      = []() -> const char* { return g_cb.iot_host      ? g_cb.iot_host()      : ""; };
    g_cfg_api.iot_product   = []() -> const char* { return g_cb.iot_product   ? g_cb.iot_product()   : ""; };
    g_cfg_api.iot_device    = []() -> const char* { return g_cb.iot_device    ? g_cb.iot_device()    : ""; };
    g_cfg_api.iot_token     = []() -> const char* { return g_cb.iot_token     ? g_cb.iot_token()     : ""; };
    g_cfg_api.iot_dtls      = []() -> int         { return g_cb.iot_dtls      ? g_cb.iot_dtls()      : 0; };

    // 8. FS API
    g_fs_api.mounted = [](KernelVolume v) -> int {
        return vol_of(v) != nullptr ? 1 : 0;
    };
    g_fs_api.usage = [](KernelVolume v, uint32_t* u, uint32_t* t, uint32_t* bs) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        if (!vol || !u || !t) return 0;
        if (bs) *bs = 4096u;
        return vol->usage(*u, *t) ? 1 : 0;
    };
    g_fs_api.stat = [](KernelVolume v, const char* path, KernelFileStat* out) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        if (!vol || !out) return 0;
        bool dir = false;
        if (!vol->stat(path, out->size, dir)) return 0;
        out->is_dir = dir ? 1 : 0;
        return 1;
    };
    g_fs_api.list_dir = [](KernelVolume v, const char* path, KernelDirCb cb_fn, void* ctx) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        if (!vol || !cb_fn) return 0;
        DirBridgeCtx b{cb_fn, ctx};
        return vol->list_dir(path, dir_bridge, &b) ? 1 : 0;
    };
    g_fs_api.remove = [](KernelVolume v, const char* path) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return (vol && vol->remove(path)) ? 1 : 0;
    };
    g_fs_api.open_read = [](KernelVolume v, const char* path, uint32_t* size) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        uint32_t s = 0;
        if (!vol || !vol->open_read(path, s)) return 0;
        if (size) *size = s;
        return 1;
    };
    g_fs_api.read_at = [](KernelVolume v, uint32_t off, uint8_t* dst, uint32_t cap) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return vol ? vol->read_at(off, dst, cap) : -1;
    };
    g_fs_api.close_read = [](KernelVolume v) {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        if (LfsVolume* vol = vol_of(v)) vol->close_read();
    };
    g_fs_api.write_begin = [](KernelVolume v, const char* path) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return (vol && vol->write_begin(path)) ? 1 : 0;
    };
    g_fs_api.write_chunk = [](KernelVolume v, const uint8_t* d, uint32_t n) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return (vol && vol->write_chunk(d, n)) ? 1 : 0;
    };
    g_fs_api.write_end = [](KernelVolume v) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return (vol && vol->write_end()) ? 1 : 0;
    };
    g_fs_api.write_abort = [](KernelVolume v) {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        if (LfsVolume* vol = vol_of(v)) vol->write_abort();
    };
    g_fs_api.format = [](KernelVolume v) -> int {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        LfsVolume* vol = vol_of(v);
        return (vol && vol->format()) ? 1 : 0;
    };

    // 9. Crypto API
    bind_crypto_api(&g_net_api, &g_loop_api, &g_sys_api, g_crypto_api);

    // 10. Applet API (runs strictly on TProcApp; nested load/unload e.g. iot->coap is safe)
    g_applet_api.load = [](const char* n, char* e, uint32_t c) -> int {
        ++g_suppress_autostart_save;
        const bool ok = g_loader.load(n, e, c);
        --g_suppress_autostart_save;
        if (ok) {
            LOG_INFO("app", "%s loaded", n);
            if (g_suppress_autostart_save == 0 && !save_autostart()) {
                LOG_WARN("app", "%s loaded but autostart.txt not saved", n);
            }
        } else {
            LOG_WARN("app", "%s load failed: %s", n, e ? e : "");
        }
        return ok ? 1 : 0;
    };
    g_applet_api.unload = [](const char* n, char* e, uint32_t c) -> int {
        ++g_suppress_autostart_save;
        const bool ok = g_loader.unload(n, e, c);
        --g_suppress_autostart_save;
        if (ok) {
            LOG_INFO("app", "%s unloaded", n);
            if (g_suppress_autostart_save == 0 && !save_autostart()) {
                LOG_WARN("app", "%s unloaded but autostart.txt not saved", n);
            }
        } else {
            LOG_WARN("app", "%s unload failed: %s", n, e ? e : "");
        }
        return ok ? 1 : 0;
    };
    g_applet_api.state = [](const char* n) -> KernelAppletState {
        return g_loader.state(n);
    };
    g_applet_api.get_function = [](const char* a, const char* f) -> void* {
        return g_loader.get_function(a, f);
    };
    g_applet_api.count = []() -> uint32_t {
        return g_loader.count();
    };
    g_applet_api.info = [](uint32_t i, KernelAppletStatus* o) -> int {
        return g_loader.info(i, o) ? 1 : 0;
    };

    // 11. Assemble root KernelApi
    g_root_api.abi    = KERNEL_ABI;
    g_root_api.sys    = &g_sys_api;
    g_root_api.loop   = &g_loop_api;
    g_root_api.log    = &g_log_api;
    g_root_api.hw     = &g_hw_api;
    g_root_api.config = &g_cfg_api;
    g_root_api.fs     = &g_fs_api;
    g_root_api.net    = &g_net_api;
    g_root_api.crypto = &g_crypto_api;
    g_root_api.applet = &g_applet_api;

    // 12. Operator console (USART2 + SWD bridge), drained by the uart applet
    g_console_api.write        = console_write;
    g_console_api.read         = console_read;
    g_console_api.set_mute     = console_set_mute;
    g_console_api.boot_command = console_boot;
    g_root_api.console         = &g_console_api;

    // 12b. Network control: peer link status, Wi-Fi and C3 OTA
    g_netctl_api.status = [](KernelNetCtlStatus* out) -> int {
        return (out && g_net_driver && g_net_driver->ctl_status(*out)) ? 1 : 0;
    };
    g_netctl_api.wifi_connect = []() -> int {
        return g_net_driver && g_net_driver->ctl_wifi_connect() ? 1 : 0;
    };
    g_netctl_api.wifi_disconnect = []() -> int {
        return g_net_driver && g_net_driver->ctl_wifi_disconnect() ? 1 : 0;
    };
    g_netctl_api.ota_begin = [](uint32_t size, const uint8_t sha256[32]) -> int {
        return g_net_driver && g_net_driver->ctl_ota_begin(size, sha256) ? 1 : 0;
    };
    g_netctl_api.ota_write = [](const uint8_t* data, uint32_t len) -> int {
        return g_net_driver && g_net_driver->ctl_ota_write(data, len) ? 1 : 0;
    };
    g_netctl_api.ota_end = []() -> int {
        return g_net_driver && g_net_driver->ctl_ota_end() ? 1 : 0;
    };
    g_netctl_api.ota_abort = []() {
        if (g_net_driver) g_net_driver->ctl_ota_abort();
    };
    g_root_api.netctl = &g_netctl_api;

    // 13. ModuleLoader (zero baked-in applets!)
    ModuleLoader::Config mcfg{};
    mcfg.store      = &g_image_store;
    mcfg.kernel_api = &g_root_api;
    mcfg.loop       = &g_loop;
    g_loader.configure(mcfg);

    uart_set_rx_wake(wake_app_isr, nullptr);
}

const KernelApi* api() noexcept { return &g_root_api; }
EventLoop&    event_loop() noexcept { return g_loop; }
NetMux&       net_mux() noexcept { return g_mux; }
ModuleLoader& module_loader() noexcept { return g_loader; }

namespace {

/// Load one applet during boot, guarding "uart" with the BKPSRAM crash flag.
void load_boot_applet(const char* name, const char* why) noexcept
{
    const bool is_uart = (std::strcmp(name, "uart") == 0);
    if (is_uart && boot_guard::skip_uart()) {
        LOG_WARN("app", "%s uart skipped (crashed on previous boot)", why);
        return;
    }
    if (is_uart) boot_guard::uart_load_begin();
    char err[48] = "";
    if (!g_applet_api.load(name, err, sizeof err)) {
        LOG_WARN("app", "%s %s: %s", why, name, err);
    }
    if (is_uart) boot_guard::uart_load_end();
}

/// Load applets by name. Never touches autostart.txt (the caller owns that decision).
void load_names(const char* const* names, size_t count, const char* why) noexcept
{
    ++g_suppress_autostart_save;
    for (size_t i = 0; i < count; ++i) {
        load_boot_applet(names[i], why);
    }
    --g_suppress_autostart_save;
}

} // namespace

/// Every apps/<name>.app on flash gets a stopped slot, so applet list, status and !APPS show all
/// installed applets, not only the ones loaded since boot.
int register_installed_cb(const char* name, uint32_t, int is_dir, void*)
{
    if (is_dir) return 1;
    const size_t n = std::strlen(name);
    if (n <= 4 || std::strcmp(name + n - 4, ".app") != 0) return 1;
    if (n - 4 >= APPLET_NAME_CAP) return 1;
    char base[APPLET_NAME_CAP];
    std::memcpy(base, name, n - 4);
    base[n - 4] = '\0';
    g_loader.register_stopped(base);
    return 1;
}

void register_installed_applets() noexcept
{
    if (g_fs_api.list_dir) g_fs_api.list_dir(KERNEL_VOL_FLASH, "apps", register_installed_cb, nullptr);
}

void load_autostart() noexcept
{
    register_installed_applets();

    if (boot_guard::safe_mode()) {
        // autostart.txt is kept as is: after !BOOT normal the full list comes back.
        // Applets outside kSafeApps (site, rpc...) stay down until !BOOT normal.
        LOG_WARN("app", "safe mode: autostart.txt ignored, loading uart,http,store,iot");
        load_names(kSafeApps, sizeof kSafeApps / sizeof kSafeApps[0], "safe mode");
        return;
    }

    char list[128]{};
    uint32_t size = 0;
    bool have = false;

    {
        kernel::rtos::MutexGuard lk(g_fs_mutex);
        if (flashfs::mounted()) {
            LfsVolume& vol = flashfs::volume();
            if (vol.open_read(kAutostartPath, size)) {
                const uint32_t n = size < sizeof(list) - 1 ? size : static_cast<uint32_t>(sizeof(list) - 1);
                have = vol.read_at(0, list, n) == static_cast<int>(n);
                vol.close_read();
            }
        }
    }

    ++g_suppress_autostart_save;
    if (!have) {
        LOG_WARN("app", "apps/autostart.txt missing: loading default applets");
        for (const char* name : kDefaultApps) {
            load_boot_applet(name, "autostart");
        }
        --g_suppress_autostart_save;
        return;
    }

    char* p = list;
    while (*p) {
        while (*p && is_sep(*p)) ++p;
        if (!*p) break;
        char* name = p;
        while (*p && !is_sep(*p)) ++p;
        const char saved = *p;
        *p = '\0';
        load_boot_applet(name, "autostart");
        *p = saved;
    }
    --g_suppress_autostart_save;
}

bool save_autostart() noexcept
{
    char list[128];
    size_t len = 0;
    {
        const uint32_t n = g_loader.count();
        for (uint32_t i = 0; i < n; ++i) {
            KernelAppletStatus st{};
            if (!g_loader.info(i, &st) || st.state != KERNEL_APP_RUNNING) continue;
            const size_t nlen = std::strlen(st.name);
            if (len + nlen + 1 >= sizeof list) break;
            std::memcpy(list + len, st.name, nlen);
            len += nlen;
            list[len++] = '\n';
        }
    }

    kernel::rtos::MutexGuard lk(g_fs_mutex);
    if (!flashfs::mounted()) return false;
    bool ok = flashfs::write_begin(kAutostartPath);
    if (ok && len > 0) ok = flashfs::write_chunk(list, static_cast<uint32_t>(len));
    if (ok) ok = flashfs::write_end();
    else    flashfs::write_abort();
    return ok;
}

size_t format_apps_json(char* out, size_t cap) noexcept
{
    if (!out || cap < 3) return 0;
    size_t len = 0;
    out[len++] = '{';

    const uint32_t n = g_loader.count();
    for (uint32_t i = 0; i < n; ++i) {
        KernelAppletStatus st{};
        if (!g_loader.info(i, &st)) continue;
        const char* s = "stopped";
        if (st.state == KERNEL_APP_RUNNING) s = "running";
        else if (st.state == KERNEL_APP_FAILED) s = "failed";
        else if (st.state == KERNEL_APP_MISSING) s = "missing";
        const int w = std::snprintf(out + len, cap - len, "%s\"%s\":\"%s\"",
                                    len > 1 ? "," : "", st.name, s);
        if (w <= 0 || len + static_cast<size_t>(w) >= cap - 1) break;
        len += static_cast<size_t>(w);
    }
    out[len++] = '}';
    out[len]   = '\0';
    return len;
}

} // namespace kernel
