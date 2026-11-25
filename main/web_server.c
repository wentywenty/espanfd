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

static void wifi_ip_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *event = data;
    ESP_LOGI(TAG, "Wi-Fi maintenance: http://" IPSTR "/", IP2STR(&event->ip_info.ip));
}

static esp_err_t index_handler(httpd_req_t *req)
{
    static const char page[] =
        "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>espanfd maintenance</title><style>"
        ":root{color-scheme:dark;--bg:#0b1220;--panel:#121d30;--line:#263750;--text:#e8eef8;--muted:#8ea0ba;--cyan:#57d6e5;--green:#6de39b;--red:#ff7777}"
        "*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:14px system-ui,-apple-system,Segoe UI,sans-serif}"
        ".shell{max-width:1080px;margin:0 auto;padding:28px 20px 48px}.top{display:flex;justify-content:space-between;align-items:flex-start;gap:20px;margin-bottom:28px}"
        ".eyebrow{color:var(--cyan);font-size:12px;font-weight:700;letter-spacing:.14em;text-transform:uppercase}.title{font-size:30px;font-weight:750;margin:7px 0 6px}.subtitle{color:var(--muted);margin:0}.live{display:flex;align-items:center;gap:8px;color:var(--muted);white-space:nowrap}.dot{width:9px;height:9px;border-radius:50%;background:var(--green);box-shadow:0 0 12px var(--green)}"
        ".grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px;margin-bottom:14px}.panel{background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:18px}.label{color:var(--muted);font-size:12px;text-transform:uppercase;letter-spacing:.08em}.value{font-size:21px;font-weight:700;margin-top:9px}.small{color:var(--muted);font-size:12px;margin-top:5px}.channels{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}.channel{position:relative;overflow:hidden}.channel:before{content:'';position:absolute;inset:0 auto 0 0;width:3px;background:var(--cyan)}.channel-head{display:flex;justify-content:space-between;align-items:center;margin-bottom:20px}.channel-name{font-size:18px;font-weight:700}.badge{font-size:12px;border:1px solid var(--line);border-radius:999px;padding:5px 9px;color:var(--muted)}.badge.on{color:var(--green);border-color:#2b7954}.rows{display:grid;grid-template-columns:1fr 1fr;gap:14px}.row span{display:block}.footer{display:flex;justify-content:space-between;color:var(--muted);font-size:12px;margin-top:18px}.error{color:var(--red)}@media(max-width:700px){.shell{padding:22px 14px 34px}.top{display:block}.live{margin-top:16px}.grid,.channels{grid-template-columns:1fr}.title{font-size:26px}}"
        "</style></head><body><main class='shell'><header class='top'><div><div class='eyebrow'>Gateway maintenance</div><div class='title'>espanfd</div><p class='subtitle'>ESP32-S31 dual-channel USB-CAN-FD gateway</p></div><div class='live'><span class='dot'></span><span id='connection'>Live</span></div></header>"
        "<section class='grid'><div class='panel'><div class='label'>Device</div><div class='value'>ESP32-S31</div><div class='small'>Function-CoreBoard-1</div></div>"
        "<div class='panel'><div class='label'>USB transport</div><div class='value'>gs_usb</div><div class='small'>SocketCAN compatible</div></div>"
        "<div class='panel'><div class='label'>Network</div><div class='value'>Ethernet + Wi-Fi</div><div class='small'>DHCP and access point enabled</div></div></section>"
        "<section class='channels'><article class='panel channel'><div class='channel-head'><div class='channel-name'>CAN 0</div><div id='badge0' class='badge'>Stopped</div></div><div class='rows'><div class='row'><div class='label'>TX GPIO</div><div id='tx0' class='value'>4</div></div><div class='row'><div class='label'>RX GPIO</div><div id='rx0' class='value'>43</div></div></div></article>"
        "<article class='panel channel'><div class='channel-head'><div class='channel-name'>CAN 1</div><div id='badge1' class='badge'>Stopped</div></div><div class='rows'><div class='row'><div class='label'>TX GPIO</div><div id='tx1' class='value'>44</div></div><div class='row'><div class='label'>RX GPIO</div><div id='rx1' class='value'>45</div></div></div></article></section>"
        "<footer class='footer'><span>Refresh interval 1 second</span><span id='updated'>Waiting for device...</span></footer></main>"
        "<script>const set=(id,v)=>document.getElementById(id).textContent=v;function refresh(){fetch('/api/status',{cache:'no-store'}).then(r=>{if(!r.ok)throw Error();return r.json()}).then(x=>{set('connection','Live');x.channels.forEach((c,i)=>{set('tx'+i,c.tx_gpio);set('rx'+i,c.rx_gpio);const b=document.getElementById('badge'+i);b.textContent=c.active?'Running':'Stopped';b.className='badge'+(c.active?' on':'')});set('updated','Updated '+new Date().toLocaleTimeString())}).catch(()=>{set('connection','Offline');set('updated','Status unavailable')})}refresh();setInterval(refresh,1000)</script></body></html>";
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
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_cfg));
    httpd_uri_t index_uri = {.uri = "/", .method = HTTP_GET, .handler = index_handler};
    httpd_uri_t status_uri = {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &index_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status_uri));
    ESP_LOGI(TAG, "Wi-Fi STA connecting to RoboParty");
    return ESP_OK;
}
