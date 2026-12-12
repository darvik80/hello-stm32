idf_component_register(
    SRCS "main.cpp"
         "bridge.cpp"
         "uart_link.cpp"
         "wifi_sta.cpp"
         "log_forward.cpp"
         "../../../common/netlink/net_link_codec.cpp"
    INCLUDE_DIRS "." "../../../common"
    REQUIRES esp_wifi nvs_flash esp_event esp_netif driver esp_timer mbedtls app_update
)
