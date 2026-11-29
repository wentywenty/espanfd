if(CONFIG_ESPANFD_USB_PCAN)
    set(usb_sources "pcan_usb.c" "../experimental/pcan/ucan.c")
else()
    set(usb_sources "gs_usb.c")
endif()

idf_component_register(
    SRCS "candlelight_main.c"
         "candlelight_twai.c"
         "identity.c"
         "firmware_update.c"
         "usb_dfu.c"
         ${usb_sources}
         "web_server.c"
         "ethernet.c"
         "ethernet_bridge.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../experimental/pcan"
    EMBED_TXTFILES "dashboard.html"
    REQUIRES esp_driver_twai esp_timer esp_wifi esp_event esp_netif esp_http_server nvs_flash esp_eth app_update
)
