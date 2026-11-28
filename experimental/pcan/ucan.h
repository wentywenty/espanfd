#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gs_usb.h"

typedef struct {
    struct gs_host_frame frame;
    uint32_t tag_low;
    uint32_t tag_high;
    uint8_t client;
    bool single_shot;
    bool self_receive;
} ucan_tx_t;

/* Return bytes consumed/written, or zero for an invalid or incomplete record. */
size_t ucan_decode_tx(const uint8_t *packet, size_t length, ucan_tx_t *out);
size_t ucan_encode_rx(uint8_t *packet, size_t capacity,
                      const ucan_tx_t *message, uint64_t timestamp_us, bool looped_back);
