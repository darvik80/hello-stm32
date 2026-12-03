//******************************************************************************
//*
//*     scmRTOS demo for STM32F4xx (STM32F407VET6), ARM GCC.
//*
//*     Three processes cooperate through OS primitives:
//*
//*       pr0  TProcTick  - OS::sleep(500 ms), then signals the blink process
//*                          through an event flag.
//*       pr1  TProcBlink - waits that event and blinks PD12.
//*       pr2  TProcEsp   - drives the ESP32-C3 AT link over USART3 in CIPMUX=1
//*                          mode, running BOTH the mini HTTP WebServer (conns
//*                          0..3) and the Cogitor IoT MQTT 5.0 client (conn 4)
//*                          cooperatively.
//*
//******************************************************************************

#include <cstdint>
#include <cstdio>

#include "stm32f4xx.h"   // __WFI, NVIC_SystemReset
#include "board/board.h"   // board_init(), uart retarget via _write()
#include <scmRTOS.h>

#include "driver/pin.h"
#include "esp-at/esp_at_stream.h"
#include "esp-at/esp_uart.h"
#include "iot/iot_client.h"
#include "iot/iot_config.h"
#include "iot/iot_device_info.h"
#include "iot/iot_metrics.h"
#include "log.h"
#include "mqtt/mqtt_client.h"
#include "service/blink_service.h"
#include "service/led_service.h"
#include "web/web_server.h"

extern "C" {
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
// Process types. Template stack size is in BYTES.
//------------------------------------------------------------------------------
typedef OS::process<OS::pr0, 256>  TProcTick;
typedef OS::process<OS::pr1, 1024> TProcBlink;
typedef OS::process<OS::pr2, 4096> TProcEsp;

TProcTick  ProcTick("tick-500ms");
TProcBlink ProcBlink("heartbeat");
TProcEsp   ProcEsp("esp-at");

//------------------------------------------------------------------------------
// Synchronization & shared ESP-AT + Web + MQTT/IoT objects.
//------------------------------------------------------------------------------
OS::TEventFlag tick_event;
OS::TEventFlag esp_rx_event;

namespace {

uint32_t rtos_now_ms()
{
    return static_cast<uint32_t>(OS::get_tick_count());
}

void do_reboot()
{
    Log::printf("iot: rebooting via NVIC_SystemReset\r\n");
    OS::sleep(100);
    NVIC_SystemReset();
}

void on_attr_update(etl::string_view payload)
{
    Log::printf("iot: desired update (%u B): %.*s\r\n",
                static_cast<unsigned>(payload.size()),
                static_cast<int>(payload.size()), payload.data());
}

void on_attr_response(etl::string_view req_id, etl::string_view payload)
{
    Log::printf("iot: attr response id=%.*s (%u B)\r\n",
                static_cast<int>(req_id.size()), req_id.data(),
                static_cast<unsigned>(payload.size()));
}

#ifndef WIFI_SSID_STRING
#define WIFI_SSID_STRING "YOUR_WIFI_SSID"
#endif
#ifndef WIFI_PASS_STRING
#define WIFI_PASS_STRING "YOUR_WIFI_PASSWORD"
#endif
constexpr const char* kWifiSsid   = WIFI_SSID_STRING;
constexpr const char* kWifiPass   = WIFI_PASS_STRING;
constexpr int         kServerPort = 80;

constexpr cogitor::iot::DeviceInfoData kDeviceInfo{};

} // namespace

constexpr EspUart::RxStrategy kEspRxStrategy = EspUart::RxStrategy::Dma;
EspUart                g_esp_uart(kEspRxStrategy);
EspAtByteStream        g_esp_stream(g_esp_uart, esp_rx_event, cogitor::iot::kIotUseTls);
EspAtMuxWebTransport   g_web_transport(g_esp_stream);
WebServer              g_web_server(g_web_transport, g_led_web);
MqttClient             g_mqtt_client(g_esp_stream, rtos_now_ms);
char                   g_ip[24] = "0.0.0.0";   // WiFi IP, set by the bring-up in TProcEsp

// Runs inside MQTT waits (connect/publish/subscribe) so HTTP never stalls for
// the length of an acknowledgement. Serves every request already received.
void serve_http_idle()
{
    while (g_web_server.serve_once(g_ip)) {}
}
cogitor::iot::IotClient  g_iot_client(g_mqtt_client, cogitor::iot::make_iot_config());
cogitor::iot::IotMetrics g_iot_metrics(30000u);

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    std::printf("\r\nscmRTOS demo on STM32F407VET6 @ 168 MHz\r\n");
    std::printf("pr0=ticker, pr1=PD12 blink, pr2=esp-at (HTTP + Cogitor IoT MQTT 5)\r\n");
    std::printf("USART3 rx: %s\r\n",
                g_esp_uart.strategy() == EspUart::RxStrategy::Dma
                    ? "DMA (burst-end interrupt)" : "byte interrupt");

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
        cogitor::iot::register_reboot_rpc(g_iot_client, do_reboot);
        g_iot_client.set_attribute_update_callback(
            cogitor::iot::AttributeUpdateCallback::create<on_attr_update>());
        g_iot_client.set_attribute_response_callback(
            cogitor::iot::AttributeResponseCallback::create<on_attr_response>());

        g_mqtt_client.set_idle_callback(serve_http_idle);
        while (!g_esp_stream.open_wifi_and_http(kWifiSsid, kWifiPass, kServerPort, g_ip, sizeof g_ip))
        {
            Log::printf("esp-mux: WiFi/HTTP bring-up failed, retrying in 3s\r\n");
            sleep(3000);
        }

        const bool iot_enabled = !cogitor::iot::make_iot_config().host.empty();
        uint32_t last_connect_try = 0;
        bool first_try = true;

        for (;;)
        {
            // 1. Serve any pending HTTP request.
            while (g_web_server.serve_once(g_ip)) {}

            // 2. Drive Cogitor IoT MQTT 5.0 client.
            if (iot_enabled)
            {
                const uint32_t now = rtos_now_ms();
                if (!g_iot_client.connected())
                {
                    if (first_try || (now - last_connect_try >= 5000u))
                    {
                        first_try        = false;
                        last_connect_try = now;
                        Log::printf("iot: connecting...\r\n");
                        const MqttStatus cst = g_iot_client.connect(15000u);
                        if (cst == MqttStatus::Ok)
                        {
                            Log::printf("iot: connected\r\n");
                            cogitor::iot::publish_device_info_and_request_desired(
                                g_iot_client, kDeviceInfo);
                            g_iot_metrics.reset(rtos_now_ms());
                        }
                        else
                        {
                            Log::printf("iot: connect failed (status=%u), retry in 5s\r\n",
                                        static_cast<unsigned>(cst));
                        }
                    }
                    sleep(20);
                }
                else
                {
                    const MqttStatus st = g_iot_client.poll(20u);
                    if (st != MqttStatus::Ok)
                    {
                        Log::printf("iot: link lost (status=%u)\r\n", static_cast<unsigned>(st));
                    }
                    else
                    {
                        cogitor::iot::MetricsSnapshot snap;
                        snap.uptime_s       = now / 1000u;
                        snap.cpu_usage_pct  = 0;
                        snap.free_ram_bytes = static_cast<uint32_t>(
                            reinterpret_cast<uintptr_t>(&_estack) -
                            reinterpret_cast<uintptr_t>(&_end));
                        snap.wifi_connected = true;
                        snap.wifi_ip        = etl::string_view(g_ip);
                        g_iot_metrics.maybe_publish(g_iot_client, now, snap);
                    }
                }
            }
            else
            {
                sleep(10);
            }
        }
    }

} // namespace OS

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
