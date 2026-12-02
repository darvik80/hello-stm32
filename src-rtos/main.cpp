//******************************************************************************
//*
//*     scmRTOS demo for STM32F4xx (STM32F407VG), ARM GCC.
//*
//*     Four processes cooperate through OS primitives, on top of the same
//*     startup / clock / UART code as the bare-metal hello_stm32f4 target:
//*
//*       pr0  TProcLed     - waits a 1 Hz event produced by the SysTick ISR
//*                            hook and blinks its timer indicator on PD14.
//*       pr1  TProcTick    - OS::sleep(500 ms), then signals the console
//*                            process through an event flag.
//*       pr2  TProcConsole - waits that event and blinks PD12.
//*       pr3  TProcEsp     - runs the WebServer gateway: the ESP32-C3 AT link
//*                            over USART3, WiFi, and a small HTTP server
//*                            (AT+CIPSERVER) that toggles the D2 LED (PA1,
//*                            sink).
//*
//*     Demonstrated OS facilities: process priorities, OS::sleep(), event
//*     flags (process->process and ISR->process), a mutex serializing printf()
//*     from multiple processes, the system-timer hook, and an idle WFI hook.
//*
//*     NOTE: this target's board.cpp has no delay_ms() - the RTOS owns SysTick.
//*     All waiting is done with OS::sleep() / event flags.
//*
//******************************************************************************

#include <cstdio>

#include "stm32f4xx.h"   // __WFI
#include "board/board.h"   // board_init(), uart retarget via _write()
#include <scmRTOS.h>

#include "esp_uart.h"    // USART3 (PC10/PC11) interrupt-driven transport to the ESP32-C3
#include "esp_at_bridge.h"  // WebTransport adapter implementing ESP-AT over EspUart
#include "driver/pin.h"    // typed GPIO line for the LED services
#include "web/web_server.h"  // transport-agnostic mini HTTP server (process pr3)
#include "service/led_service.h"    // one GPIO LED behind a service
#include "service/blink_service.h"  // periodic blink of an LedService

//------------------------------------------------------------------------------
// LED services. board_init() configures PD12..PD15 as push-pull outputs plus
// PA1. The heartbeat runs on PD12, PD14 holds the decorative timer blinker,
// and the web-controlled D2 on PA1 is wired sink (logic 0 lights it). Only D2
// is an on-board LED; PD12/PD14/PD15 reach the headers.
//------------------------------------------------------------------------------
LedService   g_led_timer("timer-led", Pin(Pin::Port::D, 14), false);
LedService   g_led_heartbeat("heartbeat-led", Pin(Pin::Port::D, 12), false);
BlinkService g_blink_timer("timer-blink", g_led_timer);
BlinkService g_blink_heartbeat("heartbeat-blink", g_led_heartbeat);
LedService   g_led_web("web-led", Pin(Pin::Port::A, 1), true);

//------------------------------------------------------------------------------
// Process types. Template stack size is in BYTES. The two printing processes
// get 1 KiB each (newlib printf needs a few hundred bytes); the ticker is tiny.
// TProcEsp runs WebServer, whose page is a static buffer, so 4 KiB of stack is
// ample.
typedef OS::process<OS::pr0, 1024> TProcLed;
typedef OS::process<OS::pr1, 256>  TProcTick;
typedef OS::process<OS::pr2, 1024> TProcConsole;
typedef OS::process<OS::pr3, 4096> TProcEsp;

// Process objects (names are used because scmRTOS_DEBUG_ENABLE == 1).
TProcLed     ProcLed("led-1hz");
TProcTick    ProcTick("tick-500ms");
TProcConsole ProcConsole("console");
TProcEsp     ProcEsp("esp-at");

//------------------------------------------------------------------------------
// Synchronization objects. Console printf() serialization lives in Log.
OS::TEventFlag timer_event;  // signaled from the SysTick ISR hook at 1 Hz
OS::TEventFlag tick_event;   // signaled by ProcTick every 500 ms
OS::TEventFlag esp_rx_event; // signaled by the USART3 RX ISR when a byte is buffered

// USART3 transport, the ESP-AT adapter that hides it, and the HTTP server that
// only talks to the adapter through WebTransport.
EspUart    g_esp_uart;
EspAtBridge g_esp_bridge(g_esp_uart, esp_rx_event);
WebServer  g_web_server(g_esp_bridge, g_led_web);

namespace {

// Access point to join. The real SSID/password are injected at build time from
// out-of-band config (see CMakeLists.txt: CMakeUserPresets.json / .env / -D),
// so they never reach the repository. Left undefined they fall back to the
// placeholders below and the gateway will not associate. 2.4 GHz only.
#ifndef WIFI_SSID_STRING
#define WIFI_SSID_STRING "YOUR_WIFI_SSID"
#endif
#ifndef WIFI_PASS_STRING
#define WIFI_PASS_STRING "YOUR_WIFI_PASSWORD"
#endif
constexpr const char* kWifiSsid = WIFI_SSID_STRING;
constexpr const char* kWifiPass = WIFI_PASS_STRING;

// TCP port the ESP-AT server listens on.
constexpr int kServerPort = 80;

} // namespace

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    // Single-threaded banner before the scheduler starts.
    std::printf("\r\nscmRTOS demo on STM32F407VG @ 168 MHz\r\n");
    std::printf("pr0=timer LED, pr1=ticker, pr2=heartbeat LED, pr3=esp-at\r\n");

    OS::run();   // never returns
}

//------------------------------------------------------------------------------
namespace OS {

    /**
     * @brief pr0: blink the timer LED once per 1 Hz system-timer event.
     */
    template <>
    OS_PROCESS void TProcLed::exec()
    {
        for (;;)
        {
            timer_event.wait();
            g_blink_timer.tick();
        }
    }

    /**
     * @brief pr1: every 500 ms, signal the console process through an event flag.
     */
    template <>
    OS_PROCESS void TProcTick::exec()
    {
        for (;;)
        {
            sleep(500);            // 500 ms
            tick_event.signal();   // process -> process notification
        }
    }

    /**
     * @brief pr2: blink the heartbeat LED once per tick event.
     */
    template <>
    OS_PROCESS void TProcConsole::exec()
    {
        for (;;)
        {
            tick_event.wait();
            g_blink_heartbeat.tick();
        }
    }

    /**
     * @brief pr3: the ESP32-C3 AT gateway process running the mini HTTP server.
     *
     * Hands the whole bring-up and request loop to WebServer, which raises the AT
     * link, joins the access point, opens the TCP server and serves requests
     * forever; the sequence retries until the link is up.
     */
    template <>
    OS_PROCESS void TProcEsp::exec()
    {
        g_web_server.run(kWifiSsid, kWifiPass, kServerPort);
    }

} // namespace OS

//------------------------------------------------------------------------------
/**
 * @brief System-timer ISR hook (1 kHz): divide down to 1 Hz and notify ProcLed.
 */
void OS::system_timer_user_hook()
{
    static const int reload_value = 1000;   // 1000 Hz / 1000 = 1 Hz
    static int counter = reload_value;
    if (!--counter)
    {
        counter = reload_value;
        timer_event.signal_isr();           // ISR -> process notification
    }
}

//------------------------------------------------------------------------------
/**
 * @brief Idle-process hook: enter low-power sleep until the next interrupt.
 */
#if scmRTOS_IDLE_HOOK_ENABLE
void OS::idle_process_user_hook()
{
    __WFI();
}
#endif

//------------------------------------------------------------------------------
/**
 * @brief USART3 receive interrupt: buffer the byte and wake the ESP process.
 *
 * Wraps the body in the ISR-aware scheduler so a context switch is deferred to
 * ISR exit, moves the received byte into the UART's ring, then signals ProcEsp
 * if it was blocked waiting for data.
 */
extern "C" void USART3_IRQHandler()
{
    OS::TISRW isr;
    EspUart::handle_rx_isr();
    esp_rx_event.signal_isr();
}
