/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <sys/param.h>
#include "candlelight_internal.h"
#include "ethernet_bridge.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_clk_tree.h"
#include "freertos/task.h"
#ifdef CONFIG_ESPANFD_USB_PCAN
#include "pcan_usb.h"
#endif

/* Convert gs_usb header fields only; payload stays in the shared gs_frame.data buffer. */
static void frame_gs_to_twai(twai_frame_t *twai_out, const struct gs_host_frame *gs_in)
{
    bool is_ext = !!(gs_in->can_id & CAN_EFF_FLAG);

    twai_out->header.id = gs_in->can_id & (is_ext ? TWAI_EXT_ID_MASK : TWAI_STD_ID_MASK);
    twai_out->header.dlc = gs_in->can_dlc;
    twai_out->header.ide = is_ext;
    twai_out->header.rtr = !!(gs_in->can_id & CAN_RTR_FLAG);
    twai_out->header.fdf = !!(gs_in->flags & GS_CAN_FLAG_FD);
    twai_out->header.brs = !!(gs_in->flags & GS_CAN_FLAG_BRS);
    twai_out->header.esi = !!(gs_in->flags & GS_CAN_FLAG_ESI);
    twai_out->header.timestamp = 0; // tx don't use timestamp
}

/* Same as frame_gs_to_twai: header only, payload already in place. */
static void frame_twai_to_gs(struct gs_host_frame *gs_out, const twai_frame_t *twai_in, uint32_t echo_id, const adapter_ctx_t *ctx)
{
    const twai_frame_header_t *twai_header = &twai_in->header;

    gs_out->echo_id = echo_id;
    gs_out->can_id = twai_header->id & (twai_header->ide ? TWAI_EXT_ID_MASK : TWAI_STD_ID_MASK);
    if (twai_header->ide) {
        gs_out->can_id |= CAN_EFF_FLAG;
    }
    if (twai_header->rtr) {
        gs_out->can_id |= CAN_RTR_FLAG;
    }
    gs_out->can_id = (twai_header->id & CAN_ERR_FLAG) ? twai_header->id : gs_out->can_id;
    gs_out->can_dlc = twai_header->dlc;
    gs_out->channel = ctx->index;
    gs_out->flags = (twai_header->fdf ? GS_CAN_FLAG_FD : 0) |
                    (twai_header->brs ? GS_CAN_FLAG_BRS : 0) |
                    (twai_header->esi ? GS_CAN_FLAG_ESI : 0);
    if (ctx->requested_mode.flags & GS_CAN_MODE_HW_TIMESTAMP) {
        /* TWAI node fills header.timestamp when timestamp_resolution_hz is enabled. */
        gs_host_frame_set_timestamp(gs_out, !!(ctx->requested_mode.flags & GS_CAN_MODE_FD), (uint32_t)twai_header->timestamp);
    }
}

static void timing_config_gs_to_twai(twai_timing_advanced_config_t *twai_bt, const struct gs_device_bittiming *gs_bt, bool is_fd)
{
    // gs_usb describes SEG1 as prop_seg + phase_seg1, but don't know them's hardware limits; split it for the TWAI HAL limits.
    twai_timing_limits_t timing_limits = {};
    twai_node_onchip_get_timing_limits(is_fd, &timing_limits);

    uint32_t whole_seg1 = gs_bt->phase_seg1 + gs_bt->prop_seg;
    twai_bt->tseg_1 = (whole_seg1 * 3) / 4;  // tseg_1 is usually larger than prop_seg.
    twai_bt->tseg_1 = MAX(timing_limits.tseg1_min, MIN(twai_bt->tseg_1, timing_limits.tseg1_max));
    twai_bt->prop_seg = whole_seg1 - twai_bt->tseg_1;
    twai_bt->tseg_2 = gs_bt->phase_seg2;
    twai_bt->sjw = gs_bt->sjw;
    twai_bt->brp = gs_bt->brp;
}

// The gs_usb driver receives state (active, warning ...) as special RX frame.
static void IRAM_ATTR make_state_change_frame(twai_frame_t *frame, twai_error_state_t new_state)
{
    twai_frame_header_t *twai_header = &frame->header;
    uint8_t *data = frame->buffer;

    memset(twai_header, 0, sizeof(twai_frame_header_t));
    memset(data, 0, CAN_ERR_DLC);

    twai_header->id = CAN_ERR_FLAG;
    twai_header->dlc = CAN_ERR_DLC;

    switch (new_state) {
    case TWAI_ERROR_ACTIVE:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_ACTIVE;
        break;
    case TWAI_ERROR_WARNING:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_TX_WARNING | CAN_ERR_CRTL_RX_WARNING;
        break;
    case TWAI_ERROR_PASSIVE:
        twai_header->id |= CAN_ERR_CRTL;
        data[1] = CAN_ERR_CRTL_TX_PASSIVE | CAN_ERR_CRTL_RX_PASSIVE;
        break;
    case TWAI_ERROR_BUS_OFF:
        twai_header->id |= CAN_ERR_BUSOFF;
        break;
    default:
        break;
    }
}

typedef struct {
    struct gs_host_frame frame;
    unsigned generation;
    unsigned size;
} usb_reply_t;

static QueueHandle_t usb_replies;
#ifndef CONFIG_ESPANFD_USB_PCAN
static SemaphoreHandle_t usb_tx_ready;

void tud_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes)
{
    if (itf == ITF_NUM_VENDOR) {
        xSemaphoreGive(usb_tx_ready);
    }
}
#endif
static SemaphoreHandle_t diagnostics_lock;
static SemaphoreHandle_t control_lock;
static const uint8_t dlc_lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};

static void queue_reply(const adapter_ctx_t *ctx, usb_reply_t *reply, BaseType_t *woken)
{
    if (atomic_load(&ctx->network_owned)) {
        if (reply->frame.echo_id == GS_HOST_FRAME_ECHO_ID_RX && !(reply->frame.can_id & CAN_ERR_FLAG)) {
            espanfd_ethernet_receive_can(&reply->frame, woken);
        }
        return;
    }
    uint32_t flags = ctx->requested_mode.flags;
    reply->size = flags & GS_CAN_MODE_FD ? GS_HOST_FRAME_FD_SIZE : GS_HOST_FRAME_CLASSIC_SIZE;
    if (flags & GS_CAN_MODE_HW_TIMESTAMP) {
        reply->size += GS_HOST_FRAME_TIMESTAMP_SIZE;
    }
    reply->generation = atomic_load(&ctx->generation);
    xQueueSendFromISR(usb_replies, reply, woken);
}

static bool twai_tx_done_callback(twai_node_handle_t handle, const twai_tx_done_event_data_t *event, void *arg)
{
    adapter_ctx_t *ctx = arg;
    adapter_tx_slot_t *slot = (adapter_tx_slot_t *)event->done_tx_frame;
    usb_reply_t reply = {.frame = slot->wire};
    if (ctx->requested_mode.flags & GS_CAN_MODE_HW_TIMESTAMP) {
        gs_host_frame_set_timestamp(&reply.frame, !!(ctx->requested_mode.flags & GS_CAN_MODE_FD),
                                    (uint32_t)esp_timer_get_time());
    }
    BaseType_t woken = pdFALSE;
    // gs_usb uses the echo to release the host TX slot, including one-shot failures.
    queue_reply(ctx, &reply, &woken);
    atomic_store(&slot->busy, false);
    return woken == pdTRUE;
}

static bool twai_rx_done_callback(twai_node_handle_t handle, const twai_rx_done_event_data_t *event, void *arg)
{
    adapter_ctx_t *ctx = arg;
    usb_reply_t reply = {0};
    twai_frame_t frame = {.buffer = reply.frame.data, .buffer_len = sizeof(reply.frame.data)};
    BaseType_t woken = pdFALSE;
    if (twai_node_receive_from_isr(handle, &frame) == ESP_OK &&
        (!frame.header.fdf || (ctx->requested_mode.flags & GS_CAN_MODE_FD))) {
        frame_twai_to_gs(&reply.frame, &frame, GS_HOST_FRAME_ECHO_ID_RX, ctx);
        queue_reply(ctx, &reply, &woken);
    }
    return woken == pdTRUE;
}

static bool twai_state_change_callback(twai_node_handle_t handle, const twai_state_change_event_data_t *event, void *arg)
{
    adapter_ctx_t *ctx = arg;
    usb_reply_t reply = {0};
    twai_frame_t frame = {.buffer = reply.frame.data, .buffer_len = sizeof(reply.frame.data)};
    make_state_change_frame(&frame, event->new_sta);
    frame_twai_to_gs(&reply.frame, &frame, GS_HOST_FRAME_ECHO_ID_RX, ctx);
    BaseType_t woken = pdFALSE;
    queue_reply(ctx, &reply, &woken);
    return woken == pdTRUE;
}

static void usb_reply_task(void *arg)
{
    usb_reply_t reply;
    for (;;) {
        xQueueReceive(usb_replies, &reply, portMAX_DELAY);
        const adapter_ctx_t *ctx = &g_channels[reply.frame.channel];
#ifdef CONFIG_ESPANFD_USB_PCAN
        if (atomic_load(&ctx->active) && atomic_load(&ctx->generation) == reply.generation) {
            espanfd_pcan_receive(&reply.frame, reply.generation);
        }
#else
        while (tud_mounted() && atomic_load(&ctx->active) &&
               atomic_load(&ctx->generation) == reply.generation) {
            /* Keep at most one complete gs_usb reply in the software FIFO. */
            if (tud_vendor_n_write_available(ITF_NUM_VENDOR) == CFG_TUD_VENDOR_TX_BUFSIZE) {
                tud_vendor_n_write(ITF_NUM_VENDOR, &reply.frame, reply.size);
                tud_vendor_n_write_flush(ITF_NUM_VENDOR);
                break;
            }
            /* Wake on USB completion, with a timeout to recheck channel lifecycle. */
            xSemaphoreTake(usb_tx_ready, pdMS_TO_TICKS(50));
        }
#endif
    }
}

esp_err_t candlelight_twai_init(void)
{
    control_lock = xSemaphoreCreateMutex();
    if (!control_lock) {
        return ESP_ERR_NO_MEM;
    }
    diagnostics_lock = xSemaphoreCreateMutex();
    if (!diagnostics_lock) {
        vSemaphoreDelete(control_lock);
        return ESP_ERR_NO_MEM;
    }
    usb_replies = xQueueCreate(128, sizeof(usb_reply_t));
    if (!usb_replies) {
        vSemaphoreDelete(diagnostics_lock);
        vSemaphoreDelete(control_lock);
        return ESP_ERR_NO_MEM;
    }
#ifndef CONFIG_ESPANFD_USB_PCAN
    usb_tx_ready = xSemaphoreCreateBinary();
    if (!usb_tx_ready) {
        vQueueDelete(usb_replies);
        vSemaphoreDelete(diagnostics_lock);
        vSemaphoreDelete(control_lock);
        return ESP_ERR_NO_MEM;
    }
#endif
    if (xTaskCreate(usb_reply_task, "can_usb_reply", 4096, NULL, 5, NULL) != pdPASS) {
#ifndef CONFIG_ESPANFD_USB_PCAN
        vSemaphoreDelete(usb_tx_ready);
#endif
        vQueueDelete(usb_replies);
        vSemaphoreDelete(diagnostics_lock);
        vSemaphoreDelete(control_lock);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

adapter_diagnostics_t candlelight_twai_diagnostics(const adapter_ctx_t *ctx)
{
    adapter_diagnostics_t snapshot = {0};
    xSemaphoreTake(diagnostics_lock, portMAX_DELAY);
    if (atomic_load(&ctx->active) &&
        twai_node_get_info(ctx->node_hdl, &snapshot.status, &snapshot.record) == ESP_OK) {
        snapshot.valid = true;
        snapshot.flags = ctx->configured_flags;
        snapshot.nominal_bitrate = ctx->nominal_bitrate;
        snapshot.data_bitrate = ctx->data_bitrate;
    }
    xSemaphoreGive(diagnostics_lock);
    return snapshot;
}

static uint32_t timing_bitrate(uint32_t clock, const twai_timing_advanced_config_t *timing)
{
    return clock / (timing->brp * (1U + timing->prop_seg + timing->tseg_1 + timing->tseg_2));
}

void candlelight_twai_send_frame(adapter_ctx_t *ctx, const struct gs_host_frame *wire)
{
    bool fd = wire->flags & GS_CAN_FLAG_FD;
    if (!ctx->node_hdl || wire->can_dlc > (fd ? 15 : 8) ||
        (fd && (!(ctx->requested_mode.flags & GS_CAN_MODE_FD) || (wire->can_id & CAN_RTR_FLAG))) ||
        (wire->can_id & CAN_ERR_FLAG)) {
        return;
    }
    for (unsigned i = 0; i < TX_SLOTS; ++i) {
        adapter_tx_slot_t *slot = &ctx->tx_slots[i];
        if (atomic_load(&slot->busy)) {
            continue;
        }
        slot->wire = *wire;
        frame_gs_to_twai(&slot->frame, &slot->wire);
        slot->frame.buffer = slot->wire.data;
        slot->frame.buffer_len = slot->frame.header.rtr ? 0 : dlc_lengths[wire->can_dlc];
        atomic_store(&slot->busy, true);
        if (twai_node_transmit(ctx->node_hdl, &slot->frame, 0) != ESP_OK) {
            atomic_store(&slot->busy, false);
        }
        return;
    }
}

void candlelight_twai_lock(void)
{
    xSemaphoreTake(control_lock, portMAX_DELAY);
}

void candlelight_twai_unlock(void)
{
    xSemaphoreGive(control_lock);
}

void candlelight_twai_network_start(adapter_ctx_t *ctx, bool fd)
{
    if (atomic_load(&ctx->active)) {
        return;
    }
    ctx->requested_bittiming = (struct gs_device_bittiming){
        .prop_seg = 69, .phase_seg1 = 70, .phase_seg2 = 20, .sjw = 10, .brp = 1,
    };
    ctx->requested_data_bittiming = (struct gs_device_bittiming){
        .prop_seg = 14, .phase_seg1 = 15, .phase_seg2 = 10, .sjw = 5, .brp = 1,
    };
    ctx->requested_mode = (struct gs_device_mode){
        .mode = GS_CAN_MODE_START, .flags = GS_CAN_MODE_ONE_SHOT | (fd ? GS_CAN_MODE_FD : 0),
    };
    atomic_store(&ctx->network_owned, true);
    if (candlelight_twai_init_and_start(ctx) != ESP_OK) {
        atomic_store(&ctx->network_owned, false);
    }
}

esp_err_t candlelight_twai_init_and_start(adapter_ctx_t *ctx)
{
    esp_err_t ret = ESP_OK;

    twai_onchip_node_config_t node_config = {
        .io_cfg = {
            .tx = ctx->tx_gpio,
            .rx = ctx->rx_gpio,
            .quanta_clk_out = GPIO_NUM_NC,
            .bus_off_indicator = GPIO_NUM_NC,
        },
        .bit_timing = {
            .bitrate = 500000,  // Just tmp bitrate for driver install, the usb will update the bitrate later.
        },
        .timestamp_resolution_hz = (ctx->requested_mode.flags & GS_CAN_MODE_HW_TIMESTAMP) ? 1000000 : 0,
        .tx_queue_depth = TX_SLOTS,
        .fail_retry_cnt = (ctx->requested_mode.flags & GS_CAN_MODE_ONE_SHOT) ? 0 : -1,
        .flags = {
            .enable_self_test = !!(ctx->requested_mode.flags & GS_CAN_MODE_LOOP_BACK),
            .enable_loopback = !!(ctx->requested_mode.flags & GS_CAN_MODE_LOOP_BACK),
            .enable_listen_only = !!(ctx->requested_mode.flags & GS_CAN_MODE_LISTEN_ONLY),
        },
    };
    ESP_GOTO_ON_ERROR(twai_new_node_onchip(&node_config, &ctx->node_hdl), err, CANDLELIGHT_TAG, "Failed to create TWAI node");

    twai_event_callbacks_t user_cbs = {
        .on_tx_done = twai_tx_done_callback,
        .on_rx_done = twai_rx_done_callback,
        .on_state_change = twai_state_change_callback,
    };
    ESP_GOTO_ON_ERROR(twai_node_register_event_callbacks(ctx->node_hdl, &user_cbs, ctx), err, CANDLELIGHT_TAG, "Failed to register TWAI callbacks");

    twai_timing_advanced_config_t btcfg = {}, dbtcfg = {}, *dbtcfg_ptr = NULL;
    timing_config_gs_to_twai(&btcfg, &ctx->requested_bittiming, false);
    // Classic TWAI maps non-zero ssp_offset to triple sampling; FD uses it as secondary sample point.
    if (ctx->requested_mode.flags & GS_CAN_MODE_TRIPLE_SAMPLE) {
        btcfg.ssp_offset = (uint8_t)(btcfg.prop_seg + btcfg.tseg_1);
    }
    ESP_LOGI(CANDLELIGHT_TAG, "btcfg brp %u prop %u seg1 %u seg2 %u sjw %u ssp %u", btcfg.brp, btcfg.prop_seg, btcfg.tseg_1, btcfg.tseg_2, btcfg.sjw, btcfg.ssp_offset);
    if (ctx->requested_mode.flags & GS_CAN_MODE_FD) {
        timing_config_gs_to_twai(&dbtcfg, &ctx->requested_data_bittiming, true);
        dbtcfg_ptr = &dbtcfg;
        ESP_LOGI(CANDLELIGHT_TAG, "dbtcfg brp %u prop %u seg1 %u seg2 %u sjw %u", dbtcfg.brp, dbtcfg.prop_seg, dbtcfg.tseg_1, dbtcfg.tseg_2, dbtcfg.sjw);
    }
    ESP_GOTO_ON_ERROR(twai_node_reconfig_timing(ctx->node_hdl, &btcfg, dbtcfg_ptr), err, CANDLELIGHT_TAG, "Failed to reconfigure TWAI timing");

    ESP_GOTO_ON_ERROR(twai_node_enable(ctx->node_hdl), err, CANDLELIGHT_TAG, "Failed to enable TWAI node");

    uint32_t clock = 0;
    esp_clk_tree_src_get_freq_hz(TWAI_CLK_SRC_DEFAULT, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &clock);
    xSemaphoreTake(diagnostics_lock, portMAX_DELAY);
    ctx->configured_flags = ctx->requested_mode.flags;
    ctx->nominal_bitrate = timing_bitrate(clock, &btcfg);
    ctx->data_bitrate = dbtcfg_ptr ? timing_bitrate(clock, dbtcfg_ptr) : 0;
    atomic_store(&ctx->active, true);
    xSemaphoreGive(diagnostics_lock);
    return ESP_OK;

err:
    candlelight_twai_stop_and_delete(ctx);
    return ret;
}

void candlelight_twai_stop_and_delete(adapter_ctx_t *ctx)
{
    xSemaphoreTake(diagnostics_lock, portMAX_DELAY);
    atomic_store(&ctx->active, false);
    xSemaphoreGive(diagnostics_lock);
    atomic_fetch_add(&ctx->generation, 1);
    if (ctx->node_hdl) {
        twai_node_disable(ctx->node_hdl);
        twai_node_delete(ctx->node_hdl);
        ctx->node_hdl = NULL;
    }
    for (unsigned i = 0; i < TX_SLOTS; ++i) {
        atomic_store(&ctx->tx_slots[i].busy, false);
    }
}
