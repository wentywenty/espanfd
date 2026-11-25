idf_component_register(
    SRCS "candlelight_main.c"
         "candlelight_twai.c"
         "gs_usb.c"
         "web_server.c"
         "ethernet.c"
         "ethernet_bridge.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_twai esp_timer esp_wifi esp_event esp_netif esp_http_server nvs_flash esp_eth
)
