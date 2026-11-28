#pragma once

#include "tinyusb.h"

void espanfd_dfu_usb_event(tinyusb_event_t *event, void *arg);

#if CFG_TUD_DFU
#define ESPANFD_DFU_LENGTH TUD_DFU_DESC_LEN(1)
#define ESPANFD_DFU_INTERFACES 1
#define ESPANFD_DFU_DESCRIPTOR(itf, str) \
    TUD_DFU_DESCRIPTOR(itf, 1, str, DFU_ATTR_CAN_DOWNLOAD | DFU_ATTR_MANIFESTATION_TOLERANT, \
                       1000, CFG_TUD_DFU_XFER_BUFSIZE),
#else
#define ESPANFD_DFU_LENGTH 0
#define ESPANFD_DFU_INTERFACES 0
#define ESPANFD_DFU_DESCRIPTOR(itf, str)
#endif
