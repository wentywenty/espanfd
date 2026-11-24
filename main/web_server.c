#include "web_server.h"
#include "candlelight_internal.h"
#include <stdio.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "espanfd_web";

static esp_err_t index_handler(httpd_req_t *req)
{
    static const char page[] =
        "<!doctype html><html><head><meta charset='utf-8'><title>espanfd</title>"
        "<style>body{font-family:Arial;max-width:760px;margin:40px auto;padding:0 18px}"
        "code,pre{background:#f3f3f3;padding:10px;border-radius:6px}"
        "table{border-collapse:collapse}td,th{padding:8px 14px;border-bottom:1px solid #ddd}</style></head>"
        "<body><h1>espanfd</h1><p>ESP32-S31 USB-CAN-FD gateway</p>"
        "<table><tr><th>Item</th><th>Value</th></tr>"
        "<tr><td>USB protocol</td><td>gs_usb</td></tr>"
        "<tr><td>CAN controllers</td><td>2 × TWAI-FD</td></tr>"
        "</table>"
        "<h2>Live status</h2><pre id='status'>loading...</pre>"
        "<script>setInterval(()=>fetch('/api/status').then(r=>r.json()).then(x=>"
        "document.getElementById('status').textContent=JSON.stringify(x,null,2)),1000);"
        "</script></body></html>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    char status[320];
    snprintf(status, sizeof(status),
             "{\"product\":\"espanfd\",\"chip\":\"ESP32-S31\","
             "\"usb_protocol\":\"gs_usb\",\"can_fd_controllers\":2,"
             "\"channels\":[{\"channel\":0,\"tx_gpio\":%d,\"rx_gpio\":%d,\"active\":%s},"
             "{\"channel\":1,\"tx_gpio\":%d,\"rx_gpio\":%d,\"active\":%s}]}",
             g_channels[0].tx_gpio, g_channels[0].rx_gpio,
             atomic_load(&g_channels[0].active) ? "true" : "false",
             g_channels[1].tx_gpio, g_channels[1].rx_gpio,
             atomic_load(&g_channels[1].active) ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, status, HTTPD_RESP_USE_STRLEN);
}

esp_err_t espanfd_web_start(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t ap = {
        .ap = {
            .ssid = "espanfd-S31",
            .ssid_len = 11,
            .channel = 1,
            .password = "espanfd123",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());

    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_cfg));
    httpd_uri_t index_uri = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    httpd_uri_t status_uri = {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &index_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status_uri));
    ESP_LOGI(TAG, "Web UI ready at http://192.168.4.1/");
    return ESP_OK;
}
