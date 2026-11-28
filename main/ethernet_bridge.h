#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "gs_usb.h"

esp_err_t espanfd_ethernet_bridge_start(void);
void espanfd_ethernet_receive_can(const struct gs_host_frame *frame, BaseType_t *woken);
