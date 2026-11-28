#include "usb_dfu.h"
#include "firmware_update.h"

#if CFG_TUD_DFU
static uint16_t next_block;

uint32_t tud_dfu_get_timeout_cb(uint8_t alt, uint8_t state)
{
    return state == DFU_MANIFEST ? 500 : 25;
}

void tud_dfu_download_cb(uint8_t alt, uint16_t block, const uint8_t *data, uint16_t length)
{
    esp_err_t err = ESP_OK;
    if (block == 0) {
        firmware_update_abort(UPDATE_USB);
        next_block = 0;
        err = firmware_update_begin(UPDATE_USB, 0);
    }
    if (err == ESP_OK && block != next_block) {
        firmware_update_abort(UPDATE_USB);
        tud_dfu_finish_flashing(DFU_STATUS_ERR_ADDRESS);
        return;
    }
    if (err == ESP_OK) {
        err = firmware_update_write(UPDATE_USB, data, length);
    }
    if (err == ESP_OK) {
        next_block++;
    }
    tud_dfu_finish_flashing(err == ESP_OK ? DFU_STATUS_OK : DFU_STATUS_ERR_WRITE);
}

void tud_dfu_manifest_cb(uint8_t alt)
{
    esp_err_t err = firmware_update_finish(UPDATE_USB);
    next_block = 0;
    tud_dfu_finish_flashing(err == ESP_OK ? DFU_STATUS_OK : DFU_STATUS_ERR_VERIFY);
}

void tud_dfu_abort_cb(uint8_t alt)
{
    next_block = 0;
    firmware_update_abort(UPDATE_USB);
}

#endif

void espanfd_dfu_usb_event(tinyusb_event_t *event, void *arg)
{
#if CFG_TUD_DFU
    if (event->id == TINYUSB_EVENT_DETACHED) {
        tud_dfu_abort_cb(0);
    }
#endif
}
