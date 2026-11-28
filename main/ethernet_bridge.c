#include "ethernet_bridge.h"

#include "candlelight_internal.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include <string.h>

#define FIRST_PORT 20000
#define PCAN_FIRST_PORT 21000
#define PCAN_HEADER_SIZE 28
#define HEADER_SIZE 5
#define MAX_DATAGRAM 1472
#define FD_LENGTH_FLAG 0x80
#ifndef CONFIG_ESPANFD_CANNELLONI_FD
#define CONFIG_ESPANFD_CANNELLONI_FD 0
#endif

static const char *TAG = "ethernet_can";
static const uint8_t lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
static QueueHandle_t queues[GS_DEVICE_CHANNEL_COUNT];
static struct in_addr peer;
static struct in_addr pcan_peer;

typedef struct {
    struct gs_host_frame frame;
    unsigned generation;
} queued_frame_t;

static size_t decode_frame(const uint8_t *data, size_t size, struct gs_host_frame *frame)
{
    if (size < 5) {
        return 0;
    }
    uint32_t id;
    memcpy(&id, data, sizeof(id));
    id = ntohl(id);
    bool fd = data[4] & FD_LENGTH_FLAG;
    bool rtr = id & CAN_RTR_FLAG;
    size_t length = data[4] & ~FD_LENGTH_FLAG;
    if ((id & CAN_ERR_FLAG) || (!(id & CAN_EFF_FLAG) && (id & 0x1ffff800U)) ||
        (fd && rtr) || length > (fd ? 64 : 8)) {
        return 0;
    }
    size_t offset = fd ? 6 : 5;
    if (size < offset + (rtr ? 0 : length)) {
        return 0;
    }
    unsigned dlc = 0;
    while (lengths[dlc] < length) {
        ++dlc;
    }
    frame->can_id = id;
    frame->can_dlc = dlc;
    frame->flags = fd ? GS_CAN_FLAG_FD | ((data[5] & 3) << 2) : 0;
    if (!rtr) {
        memcpy(frame->data, data + offset, length);
    }
    return offset + (rtr ? 0 : length);
}

static size_t encode_frame(uint8_t *data, const struct gs_host_frame *frame)
{
    uint32_t id = htonl(frame->can_id);
    memcpy(data, &id, sizeof(id));
    bool fd = frame->flags & GS_CAN_FLAG_FD;
    unsigned dlc = frame->can_dlc;
    size_t length = lengths[fd ? (dlc & 15U) : (dlc > 8 ? 8 : dlc)];
    data[4] = length | (fd ? FD_LENGTH_FLAG : 0);
    size_t offset = 5;
    if (fd) {
        data[offset++] = (frame->flags >> 2) & 3;
    }
    if (frame->can_id & CAN_RTR_FLAG) {
        return offset;
    }
    memcpy(data + offset, frame->data, length);
    return offset + length;
}

/* PEAK PCAN-Gateway, UDP data frames without handshake or CRC. */
static bool decode_pcan(const uint8_t *data, size_t size, struct gs_host_frame *frame)
{
    if (size < PCAN_HEADER_SIZE || size > PCAN_HEADER_SIZE + 64 ||
        data[0] != 0 || data[1] != size || data[2] != 0 ||
        (data[3] != 0x80 && data[3] != 0x90)) {
        return false;
    }
    bool fd = data[3] == 0x90;
    unsigned length = data[21];
    if (fd ? (length > 64 || size != PCAN_HEADER_SIZE + length) :
             (length > 8 || size != PCAN_HEADER_SIZE + 8)) {
        return false;
    }
    uint8_t flags = data[23];
    uint32_t id;
    memcpy(&id, data + 24, sizeof(id));
    id = ntohl(id);
    bool ext = id & CAN_EFF_FLAG;
    bool rtr = id & CAN_RTR_FLAG;
    if (data[22] || (flags & ~(fd ? 0x72 : 0x03)) ||
        ext != !!(flags & 2) || rtr != !!(flags & 1) ||
        fd != !!(flags & 0x10) || (id & CAN_ERR_FLAG) ||
        (!ext && (id & 0x1ffff800U))) {
        return false;
    }
    unsigned dlc = 0;
    while (lengths[dlc] < length) {
        ++dlc;
    }
    frame->can_id = id;
    frame->can_dlc = dlc;
    frame->flags = fd ? GS_CAN_FLAG_FD |
                        ((flags & 0x20) ? GS_CAN_FLAG_BRS : 0) |
                        ((flags & 0x40) ? GS_CAN_FLAG_ESI : 0) : 0;
    if (!rtr) {
        memcpy(frame->data, data + PCAN_HEADER_SIZE, length);
    }
    return true;
}

static size_t encode_pcan(uint8_t *data, const struct gs_host_frame *frame)
{
    bool fd = frame->flags & GS_CAN_FLAG_FD;
    bool rtr = frame->can_id & CAN_RTR_FLAG;
    unsigned dlc = frame->can_dlc;
    size_t length = lengths[fd ? (dlc & 15U) : (dlc > 8 ? 8 : dlc)];
    size_t size = PCAN_HEADER_SIZE + (fd ? length : 8);
    memset(data, 0, size);
    data[1] = size;
    data[3] = fd ? 0x90 : 0x80;
    data[21] = length;
    data[23] = (rtr ? 1 : 0) | ((frame->can_id & CAN_EFF_FLAG) ? 2 : 0);
    if (fd) {
        data[23] |= 0x10 | ((frame->flags & GS_CAN_FLAG_BRS) ? 0x20 : 0) |
                            ((frame->flags & GS_CAN_FLAG_ESI) ? 0x40 : 0);
    }
    uint32_t id = htonl(frame->can_id);
    memcpy(data + 24, &id, sizeof(id));
    if (!rtr) {
        memcpy(data + PCAN_HEADER_SIZE, frame->data, length);
    }
    return size;
}

static void forward_pcan(adapter_ctx_t *ctx, const uint8_t *data, size_t size)
{
    struct gs_host_frame frame = {.channel = ctx->index};
    if (!decode_pcan(data, size, &frame) ||
        (!CONFIG_ESPANFD_CANNELLONI_FD && (frame.flags & GS_CAN_FLAG_FD))) {
        return;
    }
    candlelight_twai_lock();
    candlelight_twai_network_start(ctx, CONFIG_ESPANFD_CANNELLONI_FD);
    if (atomic_load(&ctx->network_owned)) {
        candlelight_twai_send_frame(ctx, &frame);
    }
    candlelight_twai_unlock();
}

static void forward_datagram(adapter_ctx_t *ctx, const uint8_t *data, size_t size)
{
    if (size < HEADER_SIZE || size > MAX_DATAGRAM || data[0] != 2 || data[1] != 0) {
        return;
    }
    unsigned count = ((unsigned)data[3] << 8) | data[4];
    size_t offset = HEADER_SIZE;
    for (unsigned i = 0; i < count; ++i) {
        struct gs_host_frame frame = {0};
        size_t used = decode_frame(data + offset, size - offset, &frame);
        if (!used) {
            return;
        }
        offset += used;
    }
    if (offset != size) {
        return;
    }

    candlelight_twai_lock();
    candlelight_twai_network_start(ctx, CONFIG_ESPANFD_CANNELLONI_FD);
    candlelight_twai_unlock();
    offset = HEADER_SIZE;
    for (unsigned i = 0; i < count; ++i) {
        struct gs_host_frame frame = {.channel = ctx->index};
        offset += decode_frame(data + offset, size - offset, &frame);
        candlelight_twai_lock();
        if (atomic_load(&ctx->network_owned)) {
            candlelight_twai_send_frame(ctx, &frame);
        }
        candlelight_twai_unlock();
    }
}

void espanfd_ethernet_receive_can(const struct gs_host_frame *frame, BaseType_t *woken)
{
    queued_frame_t item = {
        .frame = *frame, .generation = atomic_load(&g_channels[frame->channel].generation),
    };
    xQueueSendFromISR(queues[frame->channel], &item, woken);
}

static int open_bridge_socket(unsigned port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return -1;
    }
    struct ifreq iface = {0};
    esp_netif_t *eth = esp_netif_get_handle_from_ifkey("ETH_DEF");
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (!eth || esp_netif_get_netif_impl_name(eth, iface.ifr_name) != ESP_OK ||
        setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) < 0 ||
        bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        close(fd);
        return -1;
    }
    ESP_LOGI(TAG, "UDP %u ready", port);
    return fd;
}

static int receive_datagram(int fd, const struct sockaddr_in *remote, uint8_t *packet, size_t capacity)
{
    struct sockaddr_in source = {0};
    socklen_t source_size = sizeof(source);
    int size = recvfrom(fd, packet, capacity, MSG_DONTWAIT, (struct sockaddr *)&source, &source_size);
    return size > 0 && source.sin_addr.s_addr == remote->sin_addr.s_addr &&
           source.sin_port == remote->sin_port ? size : 0;
}

static void bridge_task(void *arg)
{
    adapter_ctx_t *ctx = arg;
    unsigned port = FIRST_PORT + ctx->index;
    unsigned pcan_port = PCAN_FIRST_PORT + ctx->index;
    int fd = peer.s_addr ? open_bridge_socket(port) : -1;
    int pcan_fd = pcan_peer.s_addr ? open_bridge_socket(pcan_port) : -1;
    if ((peer.s_addr && fd < 0) || (pcan_peer.s_addr && pcan_fd < 0)) {
        ESP_LOGE(TAG, "CAN%u UDP bind failed", ctx->index);
    }
    if (fd < 0 && pcan_fd < 0) {
        vTaskDelete(NULL);
        return;
    }
    const struct sockaddr_in remote = {
        .sin_family = AF_INET, .sin_port = htons(port), .sin_addr = peer,
    };
    const struct sockaddr_in pcan_remote = {
        .sin_family = AF_INET, .sin_port = htons(pcan_port), .sin_addr = pcan_peer,
    };
    uint8_t packet[MAX_DATAGRAM + 1];
    uint8_t sequence = 0;
    for (;;) {
        fd_set ready;
        FD_ZERO(&ready);
        if (fd >= 0) FD_SET(fd, &ready);
        if (pcan_fd >= 0) FD_SET(pcan_fd, &ready);
        struct timeval timeout = {.tv_usec = 10000};
        int selected = select(1 + (fd > pcan_fd ? fd : pcan_fd), &ready, NULL, NULL, &timeout);
        if (selected > 0) {
            if (fd >= 0 && FD_ISSET(fd, &ready)) {
                int size = receive_datagram(fd, &remote, packet, sizeof(packet));
                if (size) forward_datagram(ctx, packet, size);
            }
            if (pcan_fd >= 0 && FD_ISSET(pcan_fd, &ready)) {
                int size = receive_datagram(pcan_fd, &pcan_remote, packet, sizeof(packet));
                if (size) forward_pcan(ctx, packet, size);
            }
        } else if (selected < 0) {
            vTaskDelay(1);
        }

        unsigned count = 0;
        size_t offset = HEADER_SIZE;
        queued_frame_t item;
        while (offset + 70 <= MAX_DATAGRAM && xQueueReceive(queues[ctx->index], &item, 0) == pdTRUE) {
            if (atomic_load(&ctx->network_owned) && atomic_load(&ctx->active) &&
                item.generation == atomic_load(&ctx->generation)) {
                if (fd >= 0) {
                    offset += encode_frame(packet + offset, &item.frame);
                    ++count;
                }
                if (pcan_fd >= 0) {
                    uint8_t pcan_packet[PCAN_HEADER_SIZE + 64];
                    size_t size = encode_pcan(pcan_packet, &item.frame);
                    sendto(pcan_fd, pcan_packet, size, 0,
                           (const struct sockaddr *)&pcan_remote, sizeof(pcan_remote));
                }
            }
        }
        if (count) {
            packet[0] = 2;
            packet[1] = 0;
            packet[2] = sequence++;
            packet[3] = count >> 8;
            packet[4] = count & 0xff;
            sendto(fd, packet, offset, 0, (const struct sockaddr *)&remote, sizeof(remote));
        }
    }
}

esp_err_t espanfd_ethernet_bridge_start(void)
{
    if ((CONFIG_ESPANFD_CANNELLONI_PEER[0] &&
         inet_pton(AF_INET, CONFIG_ESPANFD_CANNELLONI_PEER, &peer) != 1) ||
        (CONFIG_ESPANFD_PCAN_PEER[0] &&
         inet_pton(AF_INET, CONFIG_ESPANFD_PCAN_PEER, &pcan_peer) != 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!peer.s_addr && !pcan_peer.s_addr) {
        return ESP_OK;
    }
    for (unsigned i = 0; i < GS_DEVICE_CHANNEL_COUNT; ++i) {
        queues[i] = xQueueCreate(32, sizeof(queued_frame_t));
        if (!queues[i] || xTaskCreate(bridge_task, "ethernet_can", 4096, &g_channels[i], 5, NULL) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}
