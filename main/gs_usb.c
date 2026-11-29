/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "candlelight_internal.h"
#include "esp_clk_tree.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "usb_dfu.h"
#include "esp_netif.h"
#include "identity.h"
#include <stdio.h>
#include <string.h>

#define TUSB_DESC_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_VENDOR_DESC_LEN + TUD_CDC_DESC_LEN + ESPANFD_DFU_LENGTH)

enum {
    ITF_NUM_CDC_CONTROL = 1,
    ITF_NUM_CDC_DATA,
    ITF_NUM_TOTAL,
};

// gs_usb driver endpoints
enum {
    EDPT_VENDOR_OUT = 0x02,
    EDPT_VENDOR_IN = 0x81,
    EDPT_CDC_NOTIFICATION = 0x83,
    EDPT_CDC_OUT = 0x04,
    EDPT_CDC_IN = 0x84,
};

static struct gs_host_config host_config;
static struct gs_device_mode pending_mode;
static struct gs_device_bittiming usb_nominal[GS_DEVICE_CHANNEL_COUNT];
static struct gs_device_bittiming usb_data[GS_DEVICE_CHANNEL_COUNT];
static struct gs_device_bt_const_extended timing_caps;
static uint32_t device_timestamp_us;

static const struct gs_device_config s_device_config = {
    .icount = GS_DEVICE_CHANNEL_COUNT - 1,
    .sw_version = GS_DEVICE_SW_VERSION,
    .hw_version = GS_DEVICE_HW_VERSION,
};

// Fixed VID/PID (openmoko candleLight) so Linux loads the in-tree gs_usb driver.
static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(s_device_desc),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1D50,
    .idProduct = 0x606F,
    .bcdDevice = 0x0102,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

static const char *s_string_desc[] = {
    (const char[]){ 0x09, 0x04 },           // 0: English (0x0409)
    "Espressif System (SH).",               // 1: Manufacturer
    "TWAI based CandleLight CANFD",         // 2: Product
    NULL,                                    // 3: Serial, filled from eFuse MAC
    "espanfd Maintenance",                   // 4: CDC
    "espanfd Firmware Update",               // 5: DFU
};

static const uint8_t s_vendor_fs_config_desc[] = {
    // Config number, interface count, string index, total length, attribute, power in mA
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL + ESPANFD_DFU_INTERFACES, 0, TUSB_DESC_TOTAL_LEN, 0, 100),

    // Interface number, string index, EP Out & EP In address, EP size
    TUD_VENDOR_DESCRIPTOR(ITF_NUM_VENDOR, 0, EDPT_VENDOR_OUT, EDPT_VENDOR_IN, 64),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC_CONTROL, 4, EDPT_CDC_NOTIFICATION, 16, EDPT_CDC_OUT, EDPT_CDC_IN, 64),
    ESPANFD_DFU_DESCRIPTOR(ITF_NUM_TOTAL, 5)
};

#if (TUD_OPT_HIGH_SPEED)
static const uint8_t s_vendor_hs_config_desc[] = {
    // Config number, interface count, string index, total length, attribute, power in mA
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL + ESPANFD_DFU_INTERFACES, 0, TUSB_DESC_TOTAL_LEN, 0, 100),

    // Interface number, string index, EP Out & EP In address, EP size
    TUD_VENDOR_DESCRIPTOR(ITF_NUM_VENDOR, 0, EDPT_VENDOR_OUT, EDPT_VENDOR_IN, 512),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC_CONTROL, 4, EDPT_CDC_NOTIFICATION, 16, EDPT_CDC_OUT, EDPT_CDC_IN, 512),
    ESPANFD_DFU_DESCRIPTOR(ITF_NUM_TOTAL, 5)
};
#endif // TUD_OPT_HIGH_SPEED

static enum gs_can_state twai_state_to_gs_state(twai_error_state_t state)
{
    switch (state) {
    case TWAI_ERROR_ACTIVE:
        return GS_CAN_STATE_ERROR_ACTIVE;
    case TWAI_ERROR_WARNING:
        return GS_CAN_STATE_ERROR_WARNING;
    case TWAI_ERROR_PASSIVE:
        return GS_CAN_STATE_ERROR_PASSIVE;
    case TWAI_ERROR_BUS_OFF:
        return GS_CAN_STATE_BUS_OFF;
    default:
        return GS_CAN_STATE_STOPPED;
    }
}

static void timing_const_twai_to_gs(struct can_bt_const *bt_const, const twai_timing_limits_t *timing_limits)
{
    bt_const->tseg1_min = timing_limits->tseg1_min + timing_limits->prop_min;
    bt_const->tseg1_max = timing_limits->tseg1_max + timing_limits->prop_max;
    bt_const->tseg2_min = timing_limits->tseg2_min;
    bt_const->tseg2_max = timing_limits->tseg2_max;
    bt_const->sjw_max = timing_limits->sjw_max;
    bt_const->brp_min = timing_limits->brp_min;
    bt_const->brp_max = timing_limits->brp_max;
    bt_const->brp_inc = timing_limits->brp_inc;
}

/*
 * gs_usb vendor control path. Each bRequest has SETUP then ACK stages.
 * Typical host sequence: HOST_FORMAT -> GET_BT_CONST[_EXT] -> SET_BITTIMING
 * [-> SET_DATA_BITTIMING] -> MODE(start) ... MODE(stop).
 */
bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request)
{
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_VENDOR ||
            request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_INTERFACE ||
            request->wIndex != ITF_NUM_VENDOR) {
        return false;
    }

    ESP_LOGD(CANDLELIGHT_TAG, "tud_vendor_control_xfer_cb: request->bRequest = %d, stage = %d", request->bRequest, stage);
    switch (request->bRequest) {
    case GS_USB_BREQ_HOST_FORMAT:
    case GS_USB_BREQ_DEVICE_CONFIG:
    case GS_USB_BREQ_TIMESTAMP:
        break;
    default:
        if (request->wValue >= GS_DEVICE_CHANNEL_COUNT) {
            return false;
        }
    }

    adapter_ctx_t *ctx = &g_channels[request->wValue < GS_DEVICE_CHANNEL_COUNT ? request->wValue : 0];
    switch ((enum gs_usb_breq)request->bRequest) {
    case GS_USB_BREQ_HOST_FORMAT:           /* endianness probe */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, &host_config, sizeof(host_config));
        }
        return true;

    case GS_USB_BREQ_DEVICE_CONFIG:         /* channel count / versions */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, (void *)&s_device_config, sizeof(s_device_config));
        }
        return true;

    case GS_USB_BREQ_GET_BT_CONST:          /* classic timing limits */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, (void *)&timing_caps, sizeof(struct gs_device_bt_const));
        }
        return true;

    /* only chips who report `GS_CAN_FEATURE_BT_CONST_EXT` will trigger this request */
    case GS_USB_BREQ_GET_BT_CONST_EXT:      /* classic + FD data-phase limits */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, (void *)&timing_caps, sizeof(struct gs_device_bt_const_extended));
        }
        return true;

    case GS_USB_BREQ_SET_BITTIMING:         /* arbitration / classic bitrate */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, &usb_nominal[ctx->index], sizeof(usb_nominal[0]));
        }
        return true;

    case GS_USB_BREQ_SET_DATA_BITTIMING:    /* FD data-phase bitrate */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, &usb_data[ctx->index], sizeof(usb_data[0]));
        }
        return true;

    case GS_USB_BREQ_MODE:                  /* start/stop channel; create/delete TWAI node */
        if (stage == CONTROL_STAGE_SETUP) {
            return tud_control_xfer(rhport, request, &pending_mode, sizeof(pending_mode));
        } else if (stage == CONTROL_STAGE_ACK) {
            candlelight_twai_lock();
            if (pending_mode.mode != GS_CAN_MODE_START && atomic_load(&ctx->network_owned)) {
                candlelight_twai_unlock();
                return true;
            }
            candlelight_twai_stop_and_delete(ctx);
            atomic_store(&ctx->network_owned, false);
            ctx->requested_mode = pending_mode;
            if (pending_mode.mode == GS_CAN_MODE_START) {
                ctx->requested_bittiming = usb_nominal[ctx->index];
                ctx->requested_data_bittiming = usb_data[ctx->index];
                if (candlelight_twai_init_and_start(ctx) != ESP_OK) {
                    ctx->requested_mode.mode = GS_CAN_MODE_RESET;
                    candlelight_twai_unlock();
                    return false;
                }
            }
            candlelight_twai_unlock();
        }
        return true;

    case GS_USB_BREQ_GET_STATE:             /* error state + TEC/REC */
        if (stage == CONTROL_STAGE_SETUP) {
            ctx->device_state.state = GS_CAN_STATE_STOPPED;
            ctx->device_state.rxerr = 0;
            ctx->device_state.txerr = 0;
            candlelight_twai_lock();
            if (!atomic_load(&ctx->network_owned)) {
                adapter_diagnostics_t diag = candlelight_twai_diagnostics(ctx);
                if (diag.valid) {
                    ctx->device_state.state = twai_state_to_gs_state(diag.status.state);
                    ctx->device_state.rxerr = diag.status.rx_error_count;
                    ctx->device_state.txerr = diag.status.tx_error_count;
                }
            }
            candlelight_twai_unlock();
            return tud_control_xfer(rhport, request, &ctx->device_state, sizeof(ctx->device_state));
        }
        return true;

    case GS_USB_BREQ_TIMESTAMP:             /* µs clock for host HW timestamp sync */
        if (stage == CONTROL_STAGE_SETUP) {
            device_timestamp_us = (uint32_t)esp_timer_get_time();
            ESP_LOGI(CANDLELIGHT_TAG, "ts_sync: %u", device_timestamp_us);
            return tud_control_xfer(rhport, request, &device_timestamp_us, sizeof(device_timestamp_us));
        }
        return true;

    default:
        return false;
    }
}

/* Read the header before choosing the frame size for its channel. */
void tud_vendor_rx_cb(uint8_t itf, uint8_t const *buffer, uint16_t bufsize)
{
    static struct gs_host_frame frame;
    static unsigned pending;
    static unsigned expected = GS_HOST_FRAME_HEADER_SIZE;
    uint8_t *bytes = (uint8_t *)&frame;

    while (tud_vendor_n_available(itf)) {
        unsigned count = tud_vendor_n_read(itf, bytes + pending, expected - pending);
        if (!count) {
            break;
        }
        pending += count;
        if (pending < expected) {
            break;
        }
        if (expected == GS_HOST_FRAME_HEADER_SIZE) {
            if (frame.channel >= GS_DEVICE_CHANNEL_COUNT) {
                pending = 0;
                tud_vendor_n_read_flush(itf);
                break;
            }
            const adapter_ctx_t *ctx = &g_channels[frame.channel];
            candlelight_twai_lock();
            expected = !atomic_load(&ctx->network_owned) && (ctx->requested_mode.flags & GS_CAN_MODE_FD) ?
                       GS_HOST_FRAME_FD_SIZE : GS_HOST_FRAME_CLASSIC_SIZE;
            candlelight_twai_unlock();
            continue;
        }

        adapter_ctx_t *ctx = &g_channels[frame.channel];
        candlelight_twai_lock();
        if (!atomic_load(&ctx->network_owned)) {
            candlelight_twai_send_frame(ctx, &frame);
        }
        candlelight_twai_unlock();
        memset(&frame, 0, sizeof(frame));
        pending = 0;
        expected = GS_HOST_FRAME_HEADER_SIZE;
    }
}

void candlelight_fetch_hw_caps(void)
{
    twai_timing_limits_t timing_limits = {};
    twai_node_onchip_get_timing_limits(false, &timing_limits);
    timing_const_twai_to_gs(&timing_caps.bt_const, &timing_limits);

    uint32_t clk_src_freq_hz = 0;
    esp_clk_tree_src_get_freq_hz(TWAI_CLK_SRC_DEFAULT, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &clk_src_freq_hz);
    timing_caps.fclk_can = clk_src_freq_hz;
    timing_caps.feature = GS_CAN_FEATURE_LISTEN_ONLY | GS_CAN_FEATURE_LOOP_BACK |
                                   GS_CAN_FEATURE_ONE_SHOT | GS_CAN_FEATURE_GET_STATE |
                                   GS_CAN_FEATURE_TRIPLE_SAMPLE | GS_CAN_FEATURE_BERR_REPORTING |
                                   GS_CAN_FEATURE_HW_TIMESTAMP;

#if SOC_HAS(TWAI_FD)
    twai_node_onchip_get_timing_limits(true, &timing_limits);
    timing_const_twai_to_gs(&timing_caps.dbt_const, &timing_limits);
    timing_caps.feature |= GS_CAN_FEATURE_FD | GS_CAN_FEATURE_BT_CONST_EXT;
#endif
}

static void maintenance_rx(int itf, cdcacm_event_t *event)
{
    static char command[16];
    static size_t used;
    static bool overflow;
    uint8_t input[64];
    size_t length;

    while (tinyusb_cdcacm_read(itf, input, sizeof(input), &length) == ESP_OK && length) {
        for (size_t i = 0; i < length; i++) {
            if (input[i] != '\r' && input[i] != '\n') {
                if (used < sizeof(command) - 1) {
                    command[used++] = input[i];
                } else {
                    overflow = true;
                }
                continue;
            }
            if (!used) {
                continue;
            }
            command[used] = '\0';
            char reply[192];
            if (!overflow && used == sizeof("status") - 1 &&
                memcmp(command, "status", sizeof("status") - 1) == 0) {
                esp_netif_ip_info_t wifi = {0}, ethernet = {0};
                esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
                esp_netif_t *eth = esp_netif_get_handle_from_ifkey("ETH_DEF");
                if (sta && esp_netif_is_netif_up(sta)) {
                    esp_netif_get_ip_info(sta, &wifi);
                }
                if (eth && esp_netif_is_netif_up(eth)) {
                    esp_netif_get_ip_info(eth, &ethernet);
                }
                snprintf(reply, sizeof(reply), "Wi-Fi " IPSTR "\r\nEthernet " IPSTR
                         "\r\nCAN0 %s\r\nCAN1 %s\r\n", IP2STR(&wifi.ip), IP2STR(&ethernet.ip),
                         atomic_load(&g_channels[0].active) ? "enabled" : "stopped",
                         atomic_load(&g_channels[1].active) ? "enabled" : "stopped");
            } else {
                snprintf(reply, sizeof(reply), "Available command: status\r\n");
            }
            used = 0;
            overflow = false;
            tinyusb_cdcacm_write_queue(itf, (const uint8_t *)reply, strlen(reply));
            tinyusb_cdcacm_write_flush(itf, 0);
        }
    }
}

esp_err_t candlelight_init_usb(void)
{
    static char serial[24];
    espanfd_identity_serial(serial, sizeof(serial));
    s_string_desc[3] = serial;
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG(espanfd_dfu_usb_event);
    tusb_cfg.phy.skip_setup = false;
    tusb_cfg.phy.self_powered = false;
    tusb_cfg.descriptor.device = &s_device_desc;
    tusb_cfg.descriptor.string = s_string_desc;
    tusb_cfg.descriptor.string_count = sizeof(s_string_desc) / sizeof(s_string_desc[0]);
    tusb_cfg.descriptor.full_speed_config = s_vendor_fs_config_desc;
#if (TUD_OPT_HIGH_SPEED)
    tusb_cfg.descriptor.high_speed_config = s_vendor_hs_config_desc;
    tusb_cfg.descriptor.qualifier = NULL;
#endif // TUD_OPT_HIGH_SPEED

    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb_cfg), CANDLELIGHT_TAG, "tinyusb_driver_install failed");
    const tinyusb_config_cdcacm_t cdc = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = maintenance_rx,
    };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&cdc), CANDLELIGHT_TAG, "maintenance CDC init failed");
    ESP_LOGI(CANDLELIGHT_TAG, "tinyusb_driver_install success");
    return ESP_OK;
}
