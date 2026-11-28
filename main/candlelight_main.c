/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "candlelight_internal.h"
#include "web_server.h"
#include "ethernet.h"
#include "ethernet_bridge.h"
#include "firmware_update.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"

adapter_ctx_t g_channels[GS_DEVICE_CHANNEL_COUNT] = {
    {.index = 0, .tx_gpio = 4, .rx_gpio = 43},
    {.index = 1, .tx_gpio = 44, .rx_gpio = 45},
};

void app_main(void)
{
    ESP_ERROR_CHECK(firmware_update_init());
    ESP_ERROR_CHECK(candlelight_twai_init());
#ifndef CONFIG_ESPANFD_USB_PCAN
    candlelight_fetch_hw_caps();
#endif
    ESP_ERROR_CHECK(candlelight_init_usb());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(espanfd_web_start());
    esp_err_t ethernet_err = espanfd_ethernet_start();
    if (ethernet_err != ESP_OK) {
        ESP_LOGE(CANDLELIGHT_TAG, "Ethernet startup failed: %s", esp_err_to_name(ethernet_err));
    } else {
        esp_err_t bridge_err = espanfd_ethernet_bridge_start();
        if (bridge_err != ESP_OK) {
            ESP_LOGE(CANDLELIGHT_TAG, "Cannelloni startup failed: %s", esp_err_to_name(bridge_err));
        }
    }
    ESP_ERROR_CHECK(firmware_update_confirm_boot());
}
