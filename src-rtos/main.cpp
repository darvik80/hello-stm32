//******************************************************************************
//*
//*     scmRTOS demo for STM32F4xx (STM32F407VET6), ARM GCC.
//*
//*     Five processes, all event-driven; no process busy-waits on another:
//*
//*       pr0  TProcTick  - OS::sleep(500 ms), then signals the blink process
//*                          through an event flag.
//*       pr1  TProcBlink - waits that event and blinks PD12.
//*       pr2  TProcEsp   - ESP-AT driver: sole owner of USART3. Parses the byte
//*                          stream, sequences AT commands and CIPSEND, and hands
//*                          HTTP requests and MQTT payload to their processes.
//*       pr3  TProcHttp  - opens the link, then hands requests to the http applet.
//*       pr4  TProcIot   - Cogitor IoT MQTT 5.0 client on connection 4.
//*
//******************************************************************************

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "stm32f4xx.h"   // __WFI, NVIC_SystemReset
#include "board/board.h"   // board_init(), uart retarget via _write()
#include "board/flash_config.h"
#include <scmRTOS.h>

#include "driver/pin.h"
#include "esp-at/esp_at_driver.h"
#include "esp-at/esp_at_stream.h"
#include "esp-at/esp_uart.h"
#include "iot/iot_client.h"
#include "iot/iot_config.h"
#if IOT_TRANSPORT == IOT_TRANSPORT_COAP
#include "coap/coap_client.h"
#include "iot/iot_coap_client.h"
#if IOT_COAP_DTLS_VALUE
#include "tls/dtls_psk_stream.h"
#endif
#else
#include "mqtt/mqtt_client.h"
#endif
#include "board/device_secrets.h"
#include "iot/iot_device_info.h"
#include "iot/iot_json.h"
#include "iot/iot_log_sink.h"
#include "iot/iot_metrics.h"
#include "iot/iot_ntp.h"
#include "log.h"
#include "service/blink_service.h"
#include "service/led_service.h"
#include "applet/applet_host.h"
#include "applet/applet_loader.h"
#include "cJSON.h"
#include "storage/card_fs.h"
#include "storage/flash_fs.h"
#include "storage/sd_card.h"
#include "storage/w25q16.h"
extern "C" {
extern char _sidata;
extern char _sdata;
extern char _edata;
extern char _estack;
}

//------------------------------------------------------------------------------
// LED services.
//------------------------------------------------------------------------------
LedService   g_led_heartbeat("heartbeat-led", Pin(Pin::Port::D, 12), false);
BlinkService g_blink_heartbeat("heartbeat-blink", g_led_heartbeat);
LedService   g_led_web("web-led", Pin(Pin::Port::A, 1), true);

//------------------------------------------------------------------------------
// Process types. Template stack size is in BYTES. Lower pr number = higher priority.
//------------------------------------------------------------------------------
typedef OS::process<OS::pr0, 256>  TProcTick;
typedef OS::process<OS::pr1, 384>  TProcBlink;
typedef OS::process<OS::pr2, 2048> TProcEsp;
typedef OS::process<OS::pr3, 3072> TProcHttp;
typedef OS::process<OS::pr4, 4096> TProcIot;

TProcTick  ProcTick("tick-500ms");
TProcBlink ProcBlink("heartbeat");
TProcEsp   ProcEsp("esp-driver");
TProcHttp  ProcHttp("http");
TProcIot   ProcIot("iot");

//------------------------------------------------------------------------------
// Synchronization & shared objects.
//------------------------------------------------------------------------------
OS::TEventFlag tick_event;
OS::TEventFlag esp_rx_event;   ///< USART3 burst end (ISR) and client requests (driver wake-up)
OS::TMutex     g_log_sink_mutex;

namespace {

volatile uint32_t g_cpu_total_ticks = 0;
volatile uint32_t g_cpu_idle_ticks  = 0;
volatile uint16_t g_cpu_permille    = 0;
uint32_t          g_min_free_ram    = 0xFFFFFFFFu;

constexpr uint32_t kTotalSramBytes = 128u * 1024u;
constexpr uintptr_t kFlashOrigin   = 0x08000000u;
// Board flash capacity: STM32F407VET6 = 512 KiB, matches FLASH LENGTH in ld/STM32F407VE.ld.
// The factory size register (0x1FFF7A22) was not trusted: it read 0xFFFF on this board.
constexpr uint32_t kFlashTotalBytes = 512u * 1024u;

uint32_t measure_flash_total_bytes() noexcept
{
    return kFlashTotalBytes;
}

uint32_t measure_flash_used_bytes() noexcept
{
    const uintptr_t text_end = reinterpret_cast<uintptr_t>(&_sidata);
    const uintptr_t data_len = reinterpret_cast<uintptr_t>(&_edata) -
                               reinterpret_cast<uintptr_t>(&_sdata);
    return static_cast<uint32_t>((text_end - kFlashOrigin) + data_len);
}

const cogitor::iot::RpcParamDef kLedRpcParams[] = {
    cogitor::iot::rpc_str("action", true, "toggle"),
};

const cogitor::iot::RpcParamDef kAppRpcParams[] = {
    cogitor::iot::rpc_str("action", true, "status"),
    cogitor::iot::rpc_str("name", false, ""),
};

void on_led_rpc(cogitor::iot::IotClient& iot,
                etl::string_view request_id,
                const cogitor::iot::RpcParams& params,
                void*)
{
    etl::string_view act("status");
    params.get("action", act);
    if (act == "on") {
        g_led_web.set(true);
    } else if (act == "off") {
        g_led_web.set(false);
    } else if (act == "toggle") {
        g_led_web.set(!g_led_web.on());
    } else if (act != "status") {
        iot.respond_rpc(request_id, 400, "invalid action (use on|off|toggle|status)");
        return;
    }

    const bool on = g_led_web.on();
    LOG_INFO("iot", "rpc led action=%.*s -> %s",
             static_cast<int>(act.size()), act.data(), on ? "on" : "off");
    iot.respond_rpc(request_id, 0, "ok", on ? R"({"led":true})" : R"({"led":false})");
}

//------------------------------------------------------------------------------
// Applet control. The "app" RPC and the desired attribute "apps" both start and
// stop applets from flash; the set that runs is saved so it returns after a reboot.
// Their bodies are below, once the IoT client exists.
//------------------------------------------------------------------------------
void on_app_rpc(cogitor::iot::IotClient& iot,
                etl::string_view request_id,
                const cogitor::iot::RpcParams& params,
                void*);

//------------------------------------------------------------------------------
// RAM accounting.
//
// SRAM holds, from the bottom: static data (.data/.bss, including every process
// stack), the heap (_end .. __heap_end, bounded by _sbrk), and the area above it:
// free SRAM and the ISR stack (MSP, growing down from _estack).
// Processes run on PSP inside their own stacks, so the ISR stack is the only
// one that moves with interrupts. The area from __heap_end up to main's SP is
// painted with the scmRTOS stack pattern before the scheduler starts; the lowest
// word that no longer holds the pattern is the deepest ISR usage since boot.
//
//   freeRam    = (MSP - heap break) + unused words of all process stacks (high-water)
//   minFreeRam = (lowest ISR word - heap peak) + the same process term
//
// The heap break is the current top of malloc memory; the heap peak is its
// highest value since boot, so a short-lived allocation still lowers minFreeRam.
// Both values are in bytes. minFreeRam never exceeds freeRam.
//------------------------------------------------------------------------------
uintptr_t g_ram_paint_top = 0;              ///< Painted area ends here (exclusive): main's SP.

uintptr_t reserved_bottom() noexcept
{
    // The painted area starts above the heap: heap words are not stack pattern.
    return (heap_limit_addr() + 3u) & ~static_cast<uintptr_t>(3u);
}

uintptr_t isr_stack_low_addr() noexcept
{
    const uintptr_t top = g_ram_paint_top;
    uintptr_t p = reserved_bottom();
    while (p < top && *reinterpret_cast<volatile uint32_t*>(p) == scmRTOS_STACK_PATTERN) {
        p += 4u;
    }
    return p;   // == top when the ISR stack never went below the painted area
}

uint32_t process_stack_unused_bytes() noexcept
{
    return static_cast<uint32_t>(
        (ProcTick.stack_slack() +
         ProcBlink.stack_slack() +
         ProcEsp.stack_slack() +
         ProcHttp.stack_slack() +
         ProcIot.stack_slack()) * sizeof(stack_item_t));
}

uint32_t measure_free_ram_bytes() noexcept
{
    const uintptr_t msp = static_cast<uintptr_t>(__get_MSP());
    return static_cast<uint32_t>(msp - heap_break_addr()) + process_stack_unused_bytes();
}

uint32_t measure_min_free_ram_bytes() noexcept
{
    return static_cast<uint32_t>(isr_stack_low_addr() - heap_peak_addr()) + process_stack_unused_bytes();
}

uint32_t rtos_now_ms()
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

void log_sink_lock()   { g_log_sink_mutex.lock(); }
void log_sink_unlock() { g_log_sink_mutex.unlock(); }

void do_reboot()
{
    LOG_WARN("iot", "rebooting via NVIC_SystemReset");
    OS::sleep(100);
    NVIC_SystemReset();
}

void forward_log_to_iot(uint32_t ts_ms, LogLevel level, const char* module, const char* msg);
void apply_desired_apps(etl::string_view obj);

DeviceConfig g_device_cfg{};
bool         g_report_cfg_pending = false;

bool parse_log_level(etl::string_view s, LogLevel& out) noexcept
{
    if (s == "trace" || s == "TRACE") { out = LogLevel::Trace; return true; }
    if (s == "debug" || s == "DEBUG") { out = LogLevel::Debug; return true; }
    if (s == "info"  || s == "INFO")  { out = LogLevel::Info;  return true; }
    if (s == "warn"  || s == "WARN")  { out = LogLevel::Warn;  return true; }
    if (s == "crit"  || s == "CRIT" || s == "error" || s == "ERROR") {
        out = LogLevel::Crit;
        return true;
    }
    if (s == "off" || s == "OFF") { out = LogLevel::Off; return true; }
    return false;
}

const char* log_level_str(LogLevel lvl) noexcept
{
    switch (lvl) {
    case LogLevel::Trace: return "trace";
    case LogLevel::Debug: return "debug";
    case LogLevel::Info:  return "info";
    case LogLevel::Warn:  return "warn";
    case LogLevel::Crit:  return "crit";
    case LogLevel::Off:   return "off";
    }
    return "info";
}

void apply_log_config(const DeviceConfig& cfg) noexcept;

void handle_desired_json(etl::string_view payload)
{
    etl::string_view obj = payload;
    etl::string_view nested;
    if (cogitor::iot::json_find_raw(payload, "desired", nested) &&
        !nested.empty() && nested.front() == '{') {
        obj = nested;
    }

    apply_desired_apps(obj);

    DeviceConfig next = g_device_cfg;
    bool         seen = false;

    bool enabled = false;
    if (cogitor::iot::json_get_bool(obj, "logsEnabled", enabled)) {
        next.logs_enabled = enabled;
        seen              = true;
    }
    etl::string_view lvl_sv;
    LogLevel         lvl = next.log_level;
    if (cogitor::iot::json_get_string(obj, "logLevel", lvl_sv) &&
        parse_log_level(lvl_sv, lvl)) {
        next.log_level = lvl;
        seen           = true;
    }

    if (!seen) return;

    if (next != g_device_cfg) {
        g_device_cfg = next;
        apply_log_config(g_device_cfg);
        const bool saved = FlashConfig::save(g_device_cfg);
        LOG_INFO("iot", "log config updated: enabled=%s level=%s flash=%s",
                 g_device_cfg.logs_enabled ? "on" : "off",
                 log_level_str(g_device_cfg.log_level),
                 saved ? "saved" : "err");
        g_report_cfg_pending = true;
    }
}

void on_attr_update(etl::string_view payload)
{
    LOG_INFO("iot", "desired update (%u B): %.*s",
             static_cast<unsigned>(payload.size()),
             static_cast<int>(payload.size()), payload.data());
    handle_desired_json(payload);
}

void on_attr_response(etl::string_view req_id, etl::string_view payload)
{
    LOG_INFO("iot", "attr response id=%.*s (%u B)",
             static_cast<int>(req_id.size()), req_id.data(),
             static_cast<unsigned>(payload.size()));
    handle_desired_json(payload);
}

// Wi-Fi and IoT credentials come from the provisioned Flash block (not the image).
const DeviceSecrets::Values kSecrets = DeviceSecrets::get();
const char* const           kWifiSsid = kSecrets.wifi_ssid;
const char* const           kWifiPass = kSecrets.wifi_pass;
constexpr int         kServerPort = 80;

constexpr cogitor::iot::DeviceInfoData kDeviceInfo{};

} // namespace

constexpr EspUart::RxStrategy kEspRxStrategy = EspUart::RxStrategy::Dma;
EspUart                    g_esp_uart(kEspRxStrategy);
EspAtDriver                g_esp_driver(g_esp_uart, esp_rx_event);
EspAtHttpTransport         g_web_transport(g_esp_driver);
applet::Loader             g_applets;   // applets run from /flash/apps/, see applet/applet_loader.h
#if IOT_TRANSPORT == IOT_TRANSPORT_COAP
EspAtUdpStream             g_coap_stream(g_esp_driver);
#if IOT_COAP_DTLS_VALUE
// CoAPS: DTLS 1.2 PSK over the same UDP datagram link (identity/key per the platform rules).
const cogitor::iot::IotConfig kIotCfg = cogitor::iot::make_iot_config();
cogitor::tls::DtlsPskStream g_coap_dtls(g_coap_stream,
                                        kIotCfg.product_id, kIotCfg.device_id, kIotCfg.access_token,
                                        rtos_now_ms);
CoapClient                 g_coap_client(g_coap_dtls, rtos_now_ms);
#else
CoapClient                 g_coap_client(g_coap_stream, rtos_now_ms);
#endif
cogitor::iot::IotCoapClient g_iot_client(g_coap_client, cogitor::iot::make_iot_config());
#else
EspAtMqttStream            g_mqtt_stream(g_esp_driver, cogitor::iot::kIotUseTls);
MqttClient                 g_mqtt_client(g_mqtt_stream, rtos_now_ms);
cogitor::iot::IotMqttClient g_iot_client(g_mqtt_client, cogitor::iot::make_iot_config());
#endif
cogitor::iot::IotMetrics   g_iot_metrics(10000u);
cogitor::iot::IotNtp       g_iot_ntp(600000u);
cogitor::iot::IotLogSink   g_iot_log_sink(false, log_sink_lock, log_sink_unlock);

namespace {

void forward_log_to_iot(uint32_t ts_ms, LogLevel level, const char* module, const char* msg)
{
    g_iot_log_sink.push(ts_ms, level, module, msg);
}

void apply_log_config(const DeviceConfig& cfg) noexcept
{
    g_iot_log_sink.set_enabled(cfg.logs_enabled);
    Log::set_sink(cfg.logs_enabled ? forward_log_to_iot : nullptr, cfg.log_level);
}

void report_log_config()
{
    char buf[96];
    cogitor::iot::JsonWriter w(buf, sizeof buf);
    w.begin_object();
    w.kv_bool("logsEnabled", g_device_cfg.logs_enabled);
    w.kv_str("logLevel", etl::string_view(log_level_str(g_device_cfg.log_level)));
    w.end_object();
    if (w.ok()) {
        g_iot_client.publish_attributes(w.view());
    }
}

/// Reported attribute "apps" (the same JSON the "app" RPC returns).
void report_apps()
{
    char buf[128];
    if (g_applets.status_json(buf, sizeof buf)) {
        g_iot_client.publish_attributes(etl::string_view(buf));
    }
}

/// Copy an applet name from an RPC or attribute string into a NUL-terminated buffer.
bool copy_applet_name(etl::string_view in, char* out, size_t cap) noexcept
{
    if (in.empty() || in.size() >= cap) return false;
    for (size_t i = 0; i < in.size(); ++i) out[i] = in[i];
    out[in.size()] = '\0';
    return true;
}

/**
 * @brief Desired attribute "apps": {"site":"running","store":"stopped"}.
 *
 * Each name is any applet on flash, not a fixed list. Only the names present are
 * changed. A change is saved to flash and reported back.
 */
void apply_desired_apps(etl::string_view obj)
{
    cJSON* root = cJSON_ParseWithLength(obj.data(), obj.size());
    if (!root) return;

    const cJSON* apps = cJSON_GetObjectItemCaseSensitive(root, "apps");
    if (!cJSON_IsObject(apps)) {
        cJSON_Delete(root);
        return;
    }

    bool changed = false;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, apps) {
        if (!item->string || !cJSON_IsString(item) || !item->valuestring) continue;
        const char* name = item->string;
        if (!applet::Loader::valid_name(name)) continue;

        const etl::string_view want(item->valuestring);
        const bool running = g_applets.state(name) == applet::SlotState::Running;
        char err[48];
        if (want == "running" && !running) {
            if (g_applets.start(name, err, sizeof err)) changed = true;
            else LOG_WARN("iot", "desired apps: %s not started: %s", name, err);
        } else if (want == "stopped" && running) {
            if (g_applets.stop(name, err, sizeof err)) changed = true;
            else LOG_WARN("iot", "desired apps: %s not stopped: %s", name, err);
        }
    }
    cJSON_Delete(root);

    if (changed) {
        g_applets.save_autostart();
        report_apps();
    }
}

/**
 * @brief RPC "app": action=start|stop|status, name=<applet> (the file apps/<name>.app).
 *
 * Replies with the status JSON. start/stop persist the running set to flash.
 */
void on_app_rpc(cogitor::iot::IotClient& iot,
                etl::string_view request_id,
                const cogitor::iot::RpcParams& params,
                void*)
{
    etl::string_view action("status");
    etl::string_view name_sv;
    params.get("action", action);
    params.get("name", name_sv);

    char buf[128];
    if (action == "status") {
        if (!g_applets.status_json(buf, sizeof buf)) {
            iot.respond_rpc(request_id, 500, "status too long");
            return;
        }
        iot.respond_rpc(request_id, 0, "ok", etl::string_view(buf));
        return;
    }

    if (action != "start" && action != "stop") {
        iot.respond_rpc(request_id, 400, "invalid action (use start|stop|status)");
        return;
    }

    char name[APPLET_NAME_CAP];
    if (!copy_applet_name(name_sv, name, sizeof name) || !applet::Loader::valid_name(name)) {
        iot.respond_rpc(request_id, 400, "invalid applet name (a-z, 0-9, _; the file apps/<name>.app)");
        return;
    }

    char err[48];
    const bool ok = (action == "start") ? g_applets.start(name, err, sizeof err)
                                        : g_applets.stop(name, err, sizeof err);
    if (!ok) {
        iot.respond_rpc(request_id, 409, err);
        return;
    }

    g_applets.save_autostart();
    report_apps();
    if (!g_applets.status_json(buf, sizeof buf)) {
        iot.respond_rpc(request_id, 500, "status too long");
        return;
    }
    iot.respond_rpc(request_id, 0, "ok", etl::string_view(buf));
}

void on_ntp_response(const cogitor::iot::NtpResponse& res)
{
    const uint32_t now = rtos_now_ms();
    if (g_iot_ntp.on_response(res, now)) {
        const long long epoch_s = static_cast<long long>(g_iot_ntp.epoch_ms(now) / 1000);
        LOG_INFO("iot", "NTP synced: rtt=%ld ms, epoch=%lld s",
                 static_cast<long>(g_iot_ntp.last_rtt_ms()), epoch_s);
    }
}

} // namespace

namespace {

// Bring-up check of the on-board W25Q16 (SPI1). Runs before the scheduler starts,
// like the startup lines above, so it logs without an RTOS context.
void probe_w25q16()
{
    w25q16::init();
    w25q16::release_power_down();

    w25q16::JedecId id{};
    const bool id_ok = w25q16::read_jedec_id(id);
    uint8_t dev_mfr = 0, dev_id = 0, sr1 = 0;
    const bool dev_ok = w25q16::read_device_id(dev_mfr, dev_id);
    const bool sr_ok  = w25q16::read_status1(sr1);

    if (!id_ok) {
        LOG_WARN("flash", "W25Q16: SPI transfer timed out (CS=PA15, SCK=PB3)");
        return;
    }
    LOG_INFO("flash", "W25Q16 probe: JEDEC %02X %02X %02X, device %02X %02X, SR1 %02X",
             id.manufacturer, id.memory_type, id.capacity,
             dev_ok ? dev_mfr : 0, dev_ok ? dev_id : 0, sr_ok ? sr1 : 0);

    if (id.manufacturer == w25q16::kExpectedId.manufacturer &&
        id.memory_type  == w25q16::kExpectedId.memory_type &&
        id.capacity     == w25q16::kExpectedId.capacity) {
        LOG_INFO("flash", "W25Q16 found (2 MiB)");
    } else if (id.manufacturer == 0xFF && id.memory_type == 0xFF && id.capacity == 0xFF) {
        LOG_WARN("flash", "W25Q16 silent: MISO stays high. Check CS (PA15), SO (PB4), VCC");
    } else {
        LOG_WARN("flash", "W25Q16: unexpected JEDEC, expected EF 40 15");
    }
}

// microSD bring-up: mounts LittleFS on the whole card (formats only a blank card),
// then keeps a boot counter in boot.txt. The counter rising across power cycles
// shows the data survives a reset. Runs before the scheduler starts.
void probe_card_fs()
{
    sdcard::CardInfo card{};
    const cardfs::Result r = cardfs::mount_or_format_blank(card);

    if (r == cardfs::Result::NoCard) {
        LOG_WARN("fs", "microSD: init failed at %s", sdcard::last_error());
        return;
    }
    if (card.sectors != 0) {
        LOG_INFO("sd", "microSD: %s, %lu MiB, CID mfr %02X product %.5s serial %08lX",
                 card.type == sdcard::CardType::SdHc ? "SDHC/SDXC" : "SD (byte addressed)",
                 static_cast<unsigned long>(card.sectors / 2048u),
                 card.manufacturer, card.product, static_cast<unsigned long>(card.serial));
    }
    switch (r) {
        case cardfs::Result::Mounted:
            LOG_INFO("fs", "LittleFS mounted on microSD");
            break;
        case cardfs::Result::Formatted:
            LOG_INFO("fs", "blank card: LittleFS formatted and mounted");
            break;
        case cardfs::Result::ForeignData:
            LOG_WARN("fs", "card holds other data (sector 0 has 0x55AA), not formatted; format it explicitly");
            return;
        case cardfs::Result::Failed:
            LOG_WARN("fs", "LittleFS mount/format failed at %s", sdcard::last_error());
            return;
        case cardfs::Result::NoCard:
            return;
    }

    uint32_t used = 0, total = 0;
    if (cardfs::usage(used, total))
        LOG_INFO("fs", "blocks used %lu of %lu (4 KiB each)",
                 static_cast<unsigned long>(used), static_cast<unsigned long>(total));

    char buf[32] = {};
    uint32_t len = 0;
    unsigned boots = 0;
    if (cardfs::read_file("boot.txt", buf, sizeof buf - 1, len))
        std::sscanf(buf, "boots %u", &boots);
    ++boots;

    char out[32];
    const int n = std::snprintf(out, sizeof out, "boots %u\n", boots);
    if (n > 0 && cardfs::write_file("boot.txt", out, static_cast<uint32_t>(n)))
        LOG_INFO("fs", "boot counter %u (boot.txt)", boots);
    else
        LOG_WARN("fs", "boot counter: write failed");
}

// On-board W25Q16 as a second LittleFS volume (applets, configuration). Mounts only
// after the chip answered its JEDEC ID, so a missing chip is not formatted.
void probe_flash_fs()
{
    w25q16::JedecId id{};
    const bool answered = w25q16::read_jedec_id(id);
    const bool genuine  = answered &&
                          id.manufacturer == w25q16::kExpectedId.manufacturer &&
                          id.memory_type  == w25q16::kExpectedId.memory_type &&
                          id.capacity     == w25q16::kExpectedId.capacity;
    if (!genuine) {
        LOG_WARN("flash", "volume skipped: W25Q16 did not answer its JEDEC ID");
        return;
    }

    const LfsVolume::Result result = flashfs::mount_or_format();
    if (result == LfsVolume::Result::Mounted || result == LfsVolume::Result::Formatted) {
        uint32_t used = 0, total = 0;
        flashfs::usage(used, total);
        LOG_INFO("flash", "%s: %lu of %lu blocks used (4 KiB each)",
                 result == LfsVolume::Result::Formatted ? "blank W25Q16 formatted as /flash/"
                                                        : "volume mounted at /flash/",
                 static_cast<unsigned long>(used), static_cast<unsigned long>(total));
        return;
    }
    switch (result) {
    case LfsVolume::Result::Mounted:
    case LfsVolume::Result::Formatted:
        break;
    case LfsVolume::Result::ForeignData:
        LOG_WARN("flash", "W25Q16 holds other data, not formatted; POST /flash/format?confirm=ERASE erases it");
        break;
    case LfsVolume::Result::Failed:
        LOG_WARN("flash", "W25Q16 volume failed to mount");
        break;
    }
}

} // namespace

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    const bool from_flash = FlashConfig::load(g_device_cfg);
    if (!from_flash) {
        g_device_cfg.logs_enabled = cogitor::iot::kIotLogUpload;
        g_device_cfg.log_level    = LogLevel::Info;
    }
    apply_log_config(g_device_cfg);

    LOG_INFO("app", "scmRTOS demo on STM32F407VET6 @ 168 MHz");
    LOG_INFO("app", "pr0=ticker, pr1=PD12 blink, pr2=esp-driver, pr3=http, pr4=iot");
    LOG_INFO("app", "USART3 rx: %s (logs=%s/%s, src=%s)",
             g_esp_uart.strategy() == EspUart::RxStrategy::Dma
                 ? "DMA (burst-end interrupt)" : "byte interrupt",
             g_device_cfg.logs_enabled ? "on" : "off",
             log_level_str(g_device_cfg.log_level),
             from_flash ? "flash" : "default");

    probe_w25q16();
    probe_card_fs();
    probe_flash_fs();
    applet_host::bind(g_web_transport, g_led_web, g_applets);

    // Mark the free SRAM below main's frame for ISR stack-depth tracking. main() never
    // returns, so its frame (above the current SP) stays put. Interrupts are masked and
    // the loop makes no calls: nothing may push onto the stack while it is being written.
    {
        const uintptr_t top = static_cast<uintptr_t>(__get_MSP());
        volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(reserved_bottom());
        __disable_irq();
        for (; reinterpret_cast<uintptr_t>(p) < top; ++p) {
            *p = scmRTOS_STACK_PATTERN;
        }
        __enable_irq();
        g_ram_paint_top = top;
    }
    g_min_free_ram = measure_min_free_ram_bytes();

    OS::run();   // never returns
}

//------------------------------------------------------------------------------
/// The HTTP process body: brings the link up, then lets the http applet serve requests.
/// Never returns. The http applet is restarted if it is not running, so the board stays
/// reachable whatever happened to it.
[[noreturn]] void serve_http(const char* ssid, const char* pass, int port)
{
    for (;;) {
        char ip[40] = {};
        if (!g_web_transport.open(ssid, pass, port, ip, sizeof ip)) {
            OS::sleep(3000);
            continue;
        }
        applet_host::set_station(ssid, ip);
        LOG_INFO("http", "HTTP server on http://%s/ (port %d)", ip, port);
        g_led_web.set(false);

        for (;;) {
            if (g_applets.state(applet::Loader::kWebApplet) != applet::SlotState::Running) {
                char err[48];
                if (!g_applets.start(applet::Loader::kWebApplet, err, sizeof err))
                    LOG_WARN("http", "cannot start the http applet: %s", err);
                OS::sleep(1000);
                continue;
            }
            g_applets.serve();   // one request, or nothing when the transport was idle
        }
    }
}

namespace OS {

    template <>
    OS_PROCESS void TProcTick::exec()
    {
        for (;;)
        {
            sleep(500);
            tick_event.signal();
        }
    }

    template <>
    OS_PROCESS void TProcBlink::exec()
    {
        for (;;)
        {
            tick_event.wait();
            g_blink_heartbeat.tick();
        }
    }

    template <>
    OS_PROCESS void TProcEsp::exec()
    {
        g_esp_driver.run();   // owns USART3, never returns
    }

    template <>
    OS_PROCESS void TProcHttp::exec()
    {
        g_applets.load_autostart();   // the applets that were running before the last reboot
        serve_http(kWifiSsid, kWifiPass, kServerPort);   // bring-up, then serves forever
    }

    template <>
    OS_PROCESS void TProcIot::exec()
    {
        cogitor::iot::register_reboot_rpc(g_iot_client, do_reboot);
        g_iot_client.rpc().add("led", kLedRpcParams, on_led_rpc, nullptr,
                               "Control board LED (on/off/toggle/status)");
        g_iot_client.rpc().add("app", kAppRpcParams, on_app_rpc, nullptr,
                               "Start/stop an applet from flash (action=start|stop|status, name=<applet>)");
        g_iot_client.set_attribute_update_callback(
            cogitor::iot::AttributeUpdateCallback::create<on_attr_update>());
        g_iot_client.set_attribute_response_callback(
            cogitor::iot::AttributeResponseCallback::create<on_attr_response>());
        g_iot_client.set_ntp_response_callback(
            cogitor::iot::NtpResponseCallback::create<on_ntp_response>());

        // The MQTT stream needs the WiFi link; the driver flags it once bring-up is done.
        while (!g_esp_driver.ready())
        {
            sleep(200);
        }
        LOG_INFO("iot", "link ready, ip=%s", g_esp_driver.ip());

        if (cogitor::iot::make_iot_config().host.empty())
        {
            LOG_WARN("iot", "not provisioned: run provision_secrets, IoT disabled");
            for (;;) sleep(1000);   // IoT not configured: nothing to do
        }

        uint32_t last_connect_try = 0;
        bool     first_try        = true;

        for (;;)
        {
            const uint32_t now = rtos_now_ms();

            if (!g_iot_client.connected())
            {
                if (first_try || (now - last_connect_try >= 5000u))
                {
                    first_try        = false;
                    last_connect_try = now;
                    LOG_INFO("iot", "connecting...");
                    const MqttStatus cst = g_iot_client.connect(15000u);
                    if (cst == MqttStatus::Ok)
                    {
                        LOG_INFO("iot", "connected");
                        cogitor::iot::publish_device_info_and_request_desired(
                            g_iot_client, kDeviceInfo);
                        report_log_config();
                        report_apps();
                        g_iot_ntp.reset();
                        g_iot_ntp.request_now(g_iot_client, rtos_now_ms());
                        g_iot_metrics.reset(rtos_now_ms());
                    }
                    else
                    {
                        LOG_WARN("iot", "connect failed (status=%u), retry in 5s",
                                 static_cast<unsigned>(cst));
                    }
                }
                sleep(100);
            }
            else
            {
                // Blocks on the MQTT event for up to 200 ms: wakes at once on data.
                const MqttStatus st = g_iot_client.poll(200u);
                if (st != MqttStatus::Ok)
                {
                    LOG_WARN("iot", "link lost (status=%u)", static_cast<unsigned>(st));
                }
                else
                {
                    if (g_report_cfg_pending) {
                        g_report_cfg_pending = false;
                        report_log_config();
                    }
                    g_iot_ntp.maybe_resync(g_iot_client, now);
                    g_iot_log_sink.flush(g_iot_client,
                                         g_iot_ntp.synced() ? g_iot_ntp.offset_ms() : 0);

                    // The ISR watermark scan walks the whole painted area: once per second is plenty.
                    static uint32_t s_last_ram_scan_ms = 0;
                    if (now - s_last_ram_scan_ms >= 1000u) {
                        s_last_ram_scan_ms = now;
                        const uint32_t min_free = measure_min_free_ram_bytes();
                        if (min_free < g_min_free_ram) g_min_free_ram = min_free;
                    }

                    const uint32_t free_ram = measure_free_ram_bytes();

                    cogitor::iot::MetricsSnapshot snap;
                    snap.uptime_s           = now / 1000u;
                    snap.cpu_permille       = g_cpu_permille;
                    snap.free_ram_bytes     = free_ram;
                    snap.min_free_ram_bytes = g_min_free_ram;
                    snap.total_ram_bytes    = kTotalSramBytes;
                    snap.flash_total_bytes  = measure_flash_total_bytes();
                    snap.flash_used_bytes   = measure_flash_used_bytes();
                    snap.wifi_connected     = true;
                    snap.wifi_ip            = etl::string_view(g_esp_driver.ip());
                    g_iot_metrics.maybe_publish(g_iot_client, now, snap);
                }
            }
        }
    }

} // namespace OS

//------------------------------------------------------------------------------
#if scmRTOS_SYSTIMER_HOOK_ENABLE
struct CpuProbe : OS::TKernelAgent {
    static uint_fast8_t cur_prio() noexcept { return cur_proc_priority(); }
};

void OS::system_timer_user_hook()
{
    ++g_cpu_total_ticks;
    if (CpuProbe::cur_prio() == OS::prIDLE) {
        ++g_cpu_idle_ticks;
    }
    if (g_cpu_total_ticks >= 1000u) {
        const uint32_t busy = g_cpu_total_ticks - g_cpu_idle_ticks;
        g_cpu_permille    = static_cast<uint16_t>((busy * 1000u + g_cpu_total_ticks / 2u) / g_cpu_total_ticks);
        g_cpu_total_ticks = 0;
        g_cpu_idle_ticks  = 0;
    }
}
#endif

//------------------------------------------------------------------------------
#if scmRTOS_IDLE_HOOK_ENABLE
void OS::idle_process_user_hook()
{
    __WFI();
}
#endif

//------------------------------------------------------------------------------
extern "C" void USART3_IRQHandler()
{
    OS::TISRW isr;
    EspUart::handle_rx_isr();
    esp_rx_event.signal_isr();
}
