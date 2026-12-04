//******************************************************************************
//*
//*     scmRTOS microkernel for STM32F407VET6 (ABI 4).
//*
//*     Two cooperating processes — zero application protocols in firmware:
//*
//*       pr0  TProcEsp   - EspAtNetDriver: sole owner of USART3 (DMA RX).
//*                         Multiplexes up to 5 TCP/UDP sockets to NetMux.
//*       pr1  TProcApp   - cooperative EventLoop + UartLoader (USART2 & SWD) +
//*                         ModuleLoader hosting all dynamic applets from flash
//*                         (http, site, store, coap, mqtt, iot, ...), plus
//*                         500 ms PD12 heartbeat and IWDG watchdog kick.
//*
//******************************************************************************

#include <cstdint>
#include <cstdio>

#include "stm32f4xx.h"   // __WFI, NVIC_SystemReset
#include "board/board.h"
#include "board/device_secrets.h"
#include "board/flash_config.h"
#include <scmRTOS.h>

#include "driver/pin.h"
#include "esp-at/esp_at_net_driver.h"
#include "esp-at/esp_uart.h"
#include "iot/iot_config.h"
#include "kernel/kernel_runtime.h"
#include "log.h"
#include "service/led_service.h"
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
LedService g_led_heartbeat("heartbeat-led", Pin(Pin::Port::D, 12), false);
LedService g_led_web("web-led", Pin(Pin::Port::A, 1), true);

//------------------------------------------------------------------------------
// Process types. Template stack size is in BYTES. Lower pr = higher priority.
//------------------------------------------------------------------------------
typedef OS::process<OS::pr0, 2048> TProcEsp;
typedef OS::process<OS::pr1, 5120> TProcApp;

TProcEsp ProcEsp("esp-driver");
TProcApp ProcApp("app-loop");

//------------------------------------------------------------------------------
// Synchronization & shared drivers.
//------------------------------------------------------------------------------
OS::TEventFlag esp_rx_event;   ///< USART3 burst end (ISR) and client requests
OS::TEventFlag app_event;      ///< Network events, UART/SWD loader RX, EventLoop wake-up

constexpr EspUart::RxStrategy kEspRxStrategy = EspUart::RxStrategy::Dma;
EspUart                   g_esp_uart(kEspRxStrategy);
CCMRAM_BSS EspAtNetDriver g_esp_net(g_esp_uart, esp_rx_event, app_event);

namespace {

volatile uint32_t g_cpu_total_ticks = 0;
volatile uint32_t g_cpu_idle_ticks  = 0;
volatile uint16_t g_cpu_permille    = 0;
uint32_t          g_min_free_ram    = 0xFFFFFFFFu;
uint32_t          g_last_ram_scan   = 0;
uintptr_t         g_ram_paint_top   = 0;

void iwdg_init_8s() noexcept
{
    // LSI ~32 kHz / 256 = 125 Hz; reload 1000 -> ~8.0 s timeout.
    IWDG->KR  = 0x5555u; // enable PR/RLR write
    IWDG->PR  = 6u;      // prescaler /256
    IWDG->RLR = 1000u;
    IWDG->KR  = 0xAAAAu; // reload
    IWDG->KR  = 0xCCCCu; // start IWDG
}

void iwdg_kick() noexcept
{
    IWDG->KR = 0xAAAAu;
}

constexpr uint32_t  kTotalSramBytes  = 128u * 1024u;
constexpr uintptr_t kFlashOrigin     = 0x08000000u;
constexpr uint32_t  kFlashTotalBytes = 512u * 1024u;

const DeviceSecrets::Values kSecrets = DeviceSecrets::get();

uint32_t rtos_now_ms() noexcept
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

uint32_t measure_flash_used_bytes() noexcept
{
    const uintptr_t text_end = reinterpret_cast<uintptr_t>(&_sidata);
    const uintptr_t data_len = reinterpret_cast<uintptr_t>(&_edata) -
                               reinterpret_cast<uintptr_t>(&_sdata);
    return static_cast<uint32_t>((text_end - kFlashOrigin) + data_len);
}

uintptr_t reserved_bottom() noexcept
{
    return (heap_limit_addr() + 3u) & ~static_cast<uintptr_t>(3u);
}

uintptr_t isr_stack_low_addr() noexcept
{
    const uintptr_t top = g_ram_paint_top;
    uintptr_t p = reserved_bottom();
    while (p < top && *reinterpret_cast<volatile uint32_t*>(p) == scmRTOS_STACK_PATTERN) {
        p += 4u;
    }
    return p;
}

uint32_t process_stack_unused_bytes() noexcept
{
    return static_cast<uint32_t>(
        (ProcEsp.stack_slack() +
         ProcApp.stack_slack()) * sizeof(stack_item_t));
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
    if (cardfs::usage(used, total)) {
        LOG_INFO("fs", "blocks used %lu of %lu (4 KiB each)",
                 static_cast<unsigned long>(used), static_cast<unsigned long>(total));
    }

    char buf[32] = {};
    uint32_t len = 0;
    unsigned boots = 0;
    if (cardfs::read_file("boot.txt", buf, sizeof buf - 1, len)) {
        std::sscanf(buf, "boots %u", &boots);
    }
    ++boots;

    char out[32];
    const int n = std::snprintf(out, sizeof out, "boots %u\n", boots);
    if (n > 0 && cardfs::write_file("boot.txt", out, static_cast<uint32_t>(n))) {
        LOG_INFO("fs", "boot counter %u (boot.txt)", boots);
    } else {
        LOG_WARN("fs", "boot counter: write failed");
    }
}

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
    if (result == LfsVolume::Result::ForeignData) {
        LOG_WARN("flash", "W25Q16 holds other data, not formatted; POST /flash/format?confirm=ERASE erases it");
    } else {
        LOG_WARN("flash", "W25Q16 volume failed to mount");
    }
}

} // namespace

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    DeviceConfig cfg{};
    if (FlashConfig::load(cfg)) {
        Log::set_level(cfg.log_level);
    } else {
        Log::set_level(LogLevel::Info);
    }

    const uint32_t rcc_csr = RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    const char* reset_reason =
        (rcc_csr & RCC_CSR_WDGRSTF) ? "IWDG" :
        (rcc_csr & RCC_CSR_SFTRSTF) ? "SW" :
        (rcc_csr & RCC_CSR_PORRSTF) ? "POR" :
        (rcc_csr & RCC_CSR_PADRSTF) ? "PIN" : "OTHER";

    LOG_INFO("app", "scmRTOS microkernel (ABI %u) on STM32F407VET6 @ 168 MHz (reset=%s)",
             static_cast<unsigned>(KERNEL_ABI), reset_reason);
    if (rcc_csr & RCC_CSR_WDGRSTF) {
        LOG_WARN("app", "recovered from hardware watchdog (IWDG) reset");
    }
    LOG_INFO("app", "pr0=esp-net, pr1=app-loop (2 procs, zero built-in applets)");
    LOG_INFO("app", "USART3 rx: %s",
             g_esp_uart.strategy() == EspUart::RxStrategy::Dma
                 ? "DMA (burst-end interrupt)" : "byte interrupt");

    probe_w25q16();
    probe_card_fs();
    probe_flash_fs();

    kernel::BoardCallbacks kcb{};
    kcb.reboot = [](uint32_t delay_ms) { OS::sleep(delay_ms); NVIC_SystemReset(); };
    kcb.metrics = [](KernelMetrics* out) {
        const uint32_t now = rtos_now_ms();
        if (now - g_last_ram_scan >= 1000u) {
            g_last_ram_scan = now;
            const uint32_t mf = measure_min_free_ram_bytes();
            if (mf < g_min_free_ram) g_min_free_ram = mf;
        }
        out->uptime_s           = now / 1000u;
        out->cpu_permille       = g_cpu_permille;
        out->free_ram_bytes     = measure_free_ram_bytes();
        out->min_free_ram_bytes = g_min_free_ram;
        out->total_ram_bytes    = kTotalSramBytes;
        out->flash_used_bytes   = measure_flash_used_bytes();
        out->flash_total_bytes  = kFlashTotalBytes;
    };
    kcb.wifi_ssid    = []() -> const char* { return kSecrets.wifi_ssid; };
    kcb.wifi_pass    = []() -> const char* { return kSecrets.wifi_pass; };
    kcb.upload_token = []() -> const char* {
#ifdef WEB_UPLOAD_TOKEN
        return WEB_UPLOAD_TOKEN;
#else
        return "";
#endif
    };
    kcb.iot_host    = []() -> const char* { return kSecrets.iot_host; };
    kcb.iot_port    = []() -> uint16_t {
        return (IOT_TRANSPORT == IOT_TRANSPORT_COAP)
                   ? static_cast<uint16_t>(IOT_COAP_PORT_VALUE)
                   : static_cast<uint16_t>(IOT_PORT_VALUE);
    };
    kcb.iot_product = []() -> const char* { return kSecrets.iot_product; };
    kcb.iot_device  = []() -> const char* { return kSecrets.iot_device; };
    kcb.iot_token   = []() -> const char* { return kSecrets.iot_token; };
    kcb.iot_transport = []() -> KernelIotTransport {
        return (IOT_TRANSPORT == IOT_TRANSPORT_COAP) ? KERNEL_IOT_COAP : KERNEL_IOT_MQTT;
    };
    kcb.iot_dtls  = []() -> int { return IOT_COAP_DTLS_VALUE ? 1 : 0; };
    kcb.web_led   = &g_led_web;
    kcb.app_wake  = &app_event;
    kernel::init_runtime(kcb, g_esp_net);

    g_esp_net.set_wifi_creds(kSecrets.wifi_ssid, kSecrets.wifi_pass);
    g_esp_net.set_link_cb(
        [](const char* ip, void*) {
            kernel::event_loop().post(
                [](void* p) { kernel::event_loop().emit(KERNEL_EVT_NET_UP, p); },
                const_cast<char*>(ip));
        },
        nullptr);

    // Paint unused SRAM between heap limit and MSP for ISR watermark tracking.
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
    iwdg_init_8s();

    OS::run();   // never returns
}

namespace OS {

    template <>
    OS_PROCESS void TProcEsp::exec()
    {
        g_esp_net.run();   // owns USART3, auto-joins WiFi, never returns
    }

    template <>
    OS_PROCESS void TProcApp::exec()
    {
        g_led_web.set(false);
        kernel::event_loop().timer_add(
            500u, true,
            [](void*) { g_led_heartbeat.set(!g_led_heartbeat.on()); },
            nullptr);
        kernel::load_autostart();

        for (;;)
        {
            iwdg_kick();
            kernel::poll_uart_loader();
            g_esp_net.drain_events(kernel::net_mux());
            const uint32_t wait_ms = kernel::event_loop().step();
            if (wait_ms > 0) {
                const uint32_t cap = wait_ms > 50u ? 50u : wait_ms;
                app_event.wait(static_cast<timeout_t>(cap));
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
