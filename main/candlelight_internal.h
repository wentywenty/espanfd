/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdatomic.h>
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "gs_usb.h"
#include "version.h"

#define CANDLELIGHT_TAG "candlelight_twai"
#define GS_DEVICE_SW_VERSION ESPANFD_VERSION_CODE
#define GS_DEVICE_HW_VERSION 1
#define GS_DEVICE_CHANNEL_COUNT 2
#define ITF_NUM_VENDOR 0
#define TX_SLOTS 32

typedef struct {
    twai_frame_t frame;
    struct gs_host_frame wire;
    atomic_bool busy;
} adapter_tx_slot_t;

typedef struct {
    unsigned index;
    int tx_gpio;
    int rx_gpio;
    struct gs_device_bittiming requested_bittiming;
    struct gs_device_bittiming requested_data_bittiming;
    struct gs_device_mode requested_mode;
    struct gs_device_state device_state;
    twai_node_handle_t node_hdl;
    atomic_bool active;
    atomic_bool network_owned;
    atomic_uint generation;
    uint32_t configured_flags;
    uint32_t nominal_bitrate;
    uint32_t data_bitrate;
    adapter_tx_slot_t tx_slots[TX_SLOTS];
} adapter_ctx_t;

typedef struct {
    bool valid;
    uint32_t flags;
    uint32_t nominal_bitrate;
    uint32_t data_bitrate;
    twai_node_status_t status;
    twai_node_record_t record;
} adapter_diagnostics_t;

adapter_diagnostics_t candlelight_twai_diagnostics(const adapter_ctx_t *ctx);

extern adapter_ctx_t g_channels[GS_DEVICE_CHANNEL_COUNT];

void candlelight_fetch_hw_caps(void);
esp_err_t candlelight_init_usb(void);
esp_err_t candlelight_twai_init(void);
esp_err_t candlelight_twai_init_and_start(adapter_ctx_t *ctx);
void candlelight_twai_send_frame(adapter_ctx_t *ctx, const struct gs_host_frame *wire);
void candlelight_twai_network_start(adapter_ctx_t *ctx, bool fd);
void candlelight_twai_lock(void);
void candlelight_twai_unlock(void);
void candlelight_twai_stop_and_delete(adapter_ctx_t *ctx);
