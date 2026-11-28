#pragma once

#include <stddef.h>
#include "esp_err.h"

typedef enum {
    UPDATE_USB = 1,
    UPDATE_NETWORK,
} update_transport_t;

esp_err_t firmware_update_init(void);
esp_err_t firmware_update_confirm_boot(void);
esp_err_t firmware_update_begin(update_transport_t transport, size_t length);
esp_err_t firmware_update_write(update_transport_t transport, const void *data, size_t length);
esp_err_t firmware_update_finish(update_transport_t transport);
void firmware_update_abort(update_transport_t transport);
