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
//*       pr3  TProcHttp  - WebServer on connections 0..3 (waits for requests).
//*       pr4  TProcIot   - Cogitor IoT MQTT 5.0 client on connection 4.
//*
//******************************************************************************

#include <cstdint>
#include <cstdio>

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
#include "web/web_server.h"

extern "C" {
extern char _sidata;
extern char _sdata;
extern char _edata;
extern char _end;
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
// RAM accounting.
//
// SRAM holds, from the bottom: static data (.data/.bss, including every process
// stack), the free area, and the ISR stack (MSP, growing down from _estack).
// Processes run on PSP inside their own stacks, so the ISR stack is the only
// one that moves with interrupts. The free area between _end and the ISR stack
// is painted with the scmRTOS stack pattern before the scheduler starts; the
// lowest word that no longer holds the pattern is the deepest ISR usage since boot.
//
//   freeRam    = (MSP - _end) + unused words of all process stacks (high-water)
//   minFreeRam = (lowest ISR word - _end) + the same process term
//
// Both values are in bytes. minFreeRam never exceeds freeRam; they differ by the
// deepest ISR usage since boot.
//------------------------------------------------------------------------------
uintptr_t g_ram_paint_top = 0;              ///< Painted area ends here (exclusive): main's SP.

uintptr_t ram_bottom() noexcept
{
    return (reinterpret_cast<uintptr_t>(&_end) + 3u) & ~static_cast<uintptr_t>(3u);
}

uintptr_t isr_stack_low_addr() noexcept
{
    const uintptr_t top = g_ram_paint_top;
    uintptr_t p = ram_bottom();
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
    return static_cast<uint32_t>(msp - ram_bottom()) + process_stack_unused_bytes();
}

uint32_t measure_min_free_ram_bytes() noexcept
{
    return static_cast<uint32_t>(isr_stack_low_addr() - ram_bottom()) + process_stack_unused_bytes();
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
WebServer                  g_web_server(g_web_transport, g_led_web);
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

    // Mark the free SRAM below main's frame for ISR stack-depth tracking. main() never
    // returns, so its frame (above the current SP) stays put. Interrupts are masked and
    // the loop makes no calls: nothing may push onto the stack while it is being written.
    {
        const uintptr_t top = static_cast<uintptr_t>(__get_MSP());
        volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(ram_bottom());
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
        g_web_server.run(kWifiSsid, kWifiPass, kServerPort);   // bring-up, then serves forever
    }

    template <>
    OS_PROCESS void TProcIot::exec()
    {
        cogitor::iot::register_reboot_rpc(g_iot_client, do_reboot);
        g_iot_client.rpc().add("led", kLedRpcParams, on_led_rpc, nullptr,
                               "Control board LED (on/off/toggle/status)");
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
