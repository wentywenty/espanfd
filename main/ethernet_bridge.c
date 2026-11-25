#include "ethernet_bridge.h"

#include "candlelight_internal.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <string.h>

#define ESPANFD_UDP_PORT 3333

static const char *TAG = "espanfd_udp";

static void bridge_task(void *arg)
{
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket failed: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }
    struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(ESPANFD_UDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        ESP_LOGE(TAG, "bind UDP %d failed: errno %d", ESPANFD_UDP_PORT, errno);
        close(fd);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "Ethernet CAN bridge listening on UDP %d", ESPANFD_UDP_PORT);

    struct gs_host_frame frame;
    while (1) {
        int received = recvfrom(fd, &frame, sizeof(frame), 0, NULL, NULL);
        if (received < (int)GS_HOST_FRAME_CLASSIC_SIZE || frame.channel >= GS_DEVICE_CHANNEL_COUNT) {
            continue;
        }
        if (frame.flags & GS_CAN_FLAG_FD) {
            ESP_LOGW(TAG, "CAN-FD UDP frame received, FD forwarding is not enabled for VP230");
            continue;
        }
        adapter_ctx_t *ctx = &g_channels[frame.channel];
        if (!atomic_load(&ctx->active) && candlelight_twai_start_default(ctx) != ESP_OK) {
            ESP_LOGW(TAG, "CAN%u start failed", frame.channel);
            continue;
        }
        candlelight_twai_send_frame(ctx, &frame);
    }
}

esp_err_t espanfd_ethernet_bridge_start(void)
{
    return xTaskCreate(bridge_task, "espanfd_udp", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
