#include "bridge.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "log_forward.h"
#include "nvs_flash.h"
#include "uart_link.h"
#include "wifi_sta.h"

namespace {

constexpr const char* kTag = "app";

UartLink g_uart;
WifiSta  g_wifi;
Bridge   g_bridge;

void bridge_task(void*) noexcept
{
    ESP_LOGI(kTag, "netlink task running, UART1 %lu bit/s", static_cast<unsigned long>(g_uart.baud()));
    g_bridge.run();
}

} // namespace

extern "C" void app_main()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    if (!g_uart.init(netlink::kDefaultBaud)) {
        ESP_LOGE(kTag, "UART%d init failed", 1);
        return;
    }
    if (!g_wifi.start()) {
        ESP_LOGE(kTag, "Wi-Fi station init failed");
        return;
    }
    if (!g_wifi.configured()) {
        ESP_LOGW(kTag, "no credentials in NVS; waiting for WIFI_CONFIG");
    }

    g_bridge.init(&g_uart, &g_wifi);
    log_forward_start(&g_bridge);

    if (xTaskCreate(&bridge_task, "netlink", 8192, nullptr, 5, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "cannot start the netlink task");
    }
}
