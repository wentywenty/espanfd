#include "web_server.h"
#include "candlelight_internal.h"
#include "firmware_update.h"
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "espanfd_web";

static void wifi_ip_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *event = data;
    ESP_LOGI(TAG, "Wi-Fi maintenance: http://" IPSTR "/", IP2STR(&event->ip_info.ip));
}

extern const char dashboard[] asm("_binary_dashboard_html_start");

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, dashboard, HTTPD_RESP_USE_STRLEN);
}

static void read_ipv4(const char *key, esp_netif_ip_info_t *ip)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey(key);
    if (netif && esp_netif_is_netif_up(netif)) {
        esp_netif_get_ip_info(netif, ip);
    }
}

static void channel_json(char *out, size_t size, const adapter_ctx_t *ctx)
{
    adapter_diagnostics_t diag = candlelight_twai_diagnostics(ctx);
    const char *state = "Stopped";
    if (diag.valid) {
        switch (diag.status.state) {
        case TWAI_ERROR_ACTIVE: state = "Error active"; break;
        case TWAI_ERROR_WARNING: state = "Error warning"; break;
        case TWAI_ERROR_PASSIVE: state = "Error passive"; break;
        case TWAI_ERROR_BUS_OFF: state = "Bus off"; break;
        default: state = "Unknown"; break;
        }
    }
    const char *mode = (diag.flags & GS_CAN_MODE_LISTEN_ONLY) ? "Listen only" :
                       (diag.flags & GS_CAN_MODE_LOOP_BACK) ? "Loopback" : "Normal";
    snprintf(out, size,
             "{\"channel\":%u,\"tx_gpio\":%d,\"rx_gpio\":%d,\"active\":%s,"
             "\"state\":\"%s\",\"mode\":\"%s\",\"fd\":%s,\"bitrate\":%lu,"
             "\"data_bitrate\":%lu,\"tec\":%u,\"rec\":%u,\"bus_errors\":%lu}",
             ctx->index, ctx->tx_gpio, ctx->rx_gpio, diag.valid ? "true" : "false",
             state, mode, (diag.flags & GS_CAN_MODE_FD) ? "true" : "false",
             (unsigned long)diag.nominal_bitrate, (unsigned long)diag.data_bitrate,
             (unsigned)diag.status.tx_error_count, (unsigned)diag.status.rx_error_count,
             (unsigned long)diag.record.bus_err_num);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    esp_netif_ip_info_t wifi = {0}, ethernet = {0};
    read_ipv4("WIFI_STA_DEF", &wifi);
    read_ipv4("ETH_DEF", &ethernet);
    wifi_ap_record_t ap = {0};
    bool associated = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;

    char can0[256], can1[256], status[1024];
    channel_json(can0, sizeof(can0), &g_channels[0]);
    channel_json(can1, sizeof(can1), &g_channels[1]);
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t app_state;
    bool app_confirmed = running->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY ||
                         (esp_ota_get_state_partition(running, &app_state) == ESP_OK &&
                          app_state == ESP_OTA_IMG_VALID);
    int length = snprintf(status, sizeof(status),
             "{\"product\":\"espanfd\",\"chip\":\"ESP32-S31\","
             "\"usb_protocol\":\"gs_usb\",\"can_fd_controllers\":2,"
             "\"app_slot\":\"%s\",\"app_confirmed\":%s,\"ota_enabled\":%s,"
             "\"uptime_s\":%llu,\"free_heap\":%lu,"
             "\"wifi\":{\"associated\":%s,\"ipv4\":\"" IPSTR "\",\"rssi\":%d,\"channel\":%u},"
             "\"ethernet\":{\"ipv4\":\"" IPSTR "\"},\"channels\":[%s,%s]}",
             running->label, app_confirmed ? "true" : "false",
             sizeof(CONFIG_ESPANFD_OTA_TOKEN) > 16 ? "true" : "false",
             (unsigned long long)(esp_timer_get_time() / 1000000),
             (unsigned long)esp_get_free_heap_size(), associated ? "true" : "false",
             IP2STR(&wifi.ip), ap.rssi, (unsigned)ap.primary, IP2STR(&ethernet.ip), can0, can1);
    if (length < 0 || (size_t)length >= sizeof(status)) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Status unavailable");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, status, length);
}

static esp_err_t ota_handler(httpd_req_t *req)
{
    static const char auth[] = "Bearer " CONFIG_ESPANFD_OTA_TOKEN;
    char provided[sizeof(auth)];
    if (sizeof(CONFIG_ESPANFD_OTA_TOKEN) <= 16 ||
        httpd_req_get_hdr_value_str(req, "Authorization", provided, sizeof(provided)) != ESP_OK ||
        strlen(provided) != sizeof(auth) - 1) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "OTA token required");
    }
    unsigned mismatch = 0;
    for (size_t i = 0; i < sizeof(auth) - 1; i++) {
        mismatch |= (unsigned char)provided[i] ^ (unsigned char)auth[i];
    }
    if (mismatch) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Invalid OTA token");
    }

    char type[32];
    if (req->content_len == 0 ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/octet-stream") != 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Send the app binary as application/octet-stream");
    }

    esp_err_t err = firmware_update_begin(UPDATE_NETWORK, req->content_len);
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "An update is in progress");
    }
    if (err == ESP_ERR_INVALID_SIZE) {
        httpd_resp_set_status(req, "413 Content Too Large");
        return httpd_resp_sendstr(req, "Image exceeds the OTA slot");
    }
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    uint8_t buffer[1024];
    size_t remaining = req->content_len;
    while (remaining) {
        size_t limit = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        int received = httpd_req_recv(req, (char *)buffer, limit);
        if (received <= 0) {
            firmware_update_abort(UPDATE_NETWORK);
            return ESP_FAIL;
        }
        err = firmware_update_write(UPDATE_NETWORK, buffer, received);
        if (err != ESP_OK) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
        }
        remaining -= received;
    }
    err = firmware_update_finish(UPDATE_NETWORK);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");
}

esp_err_t espanfd_web_start(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t station = {
        .sta = {
            .ssid = "RoboParty",
            .password = "jujujuju",
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_ip_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &station));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());

    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    http_cfg.stack_size = 6144;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_cfg));
    httpd_uri_t index_uri = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    httpd_uri_t status_uri = {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &index_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status_uri));
    if (sizeof(CONFIG_ESPANFD_OTA_TOKEN) > 16) {
        const httpd_uri_t ota_uri = {.uri = "/api/ota", .method = HTTP_POST, .handler = ota_handler};
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &ota_uri));
    }
    ESP_LOGI(TAG, "Wi-Fi STA connecting to RoboParty");
    return ESP_OK;
}
