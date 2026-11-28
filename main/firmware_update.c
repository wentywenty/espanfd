#include "firmware_update.h"

#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "espanfd_update";
static SemaphoreHandle_t lock;
static esp_timer_handle_t maintenance_timer;
static const esp_partition_t *target;
static esp_ota_handle_t handle;
static update_transport_t owner;
static size_t written;
static size_t expected;
static int64_t last_write;
static int64_t reboot_at;

static void abort_locked(void)
{
    esp_ota_abort(handle);
    owner = 0;
}

static void maintain_update(void *arg)
{
    if (xSemaphoreTake(lock, 0) != pdTRUE) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (owner == UPDATE_USB && now - last_write > 30000000) {
        abort_locked();
    }
    bool reboot = reboot_at && now >= reboot_at;
    xSemaphoreGive(lock);
    if (reboot) {
        esp_restart();
    }
}

esp_err_t firmware_update_init(void)
{
    lock = xSemaphoreCreateMutex();
    if (!lock) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t args = {.callback = maintain_update, .name = "fw_update"};
    esp_err_t err = esp_timer_create(&args, &maintenance_timer);
    return err == ESP_OK ? esp_timer_start_periodic(maintenance_timer, 250000) : err;
}

esp_err_t firmware_update_confirm_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Confirming boot from %s", running->label);
        return esp_ota_mark_app_valid_cancel_rollback();
    }
    return ESP_OK;
}

esp_err_t firmware_update_begin(update_transport_t transport, size_t length)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (!owner && !reboot_at) {
        target = esp_ota_get_next_update_partition(NULL);
        if (!target) {
            err = ESP_ERR_NOT_FOUND;
        } else if (length > target->size) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
            if (err == ESP_OK) {
                owner = transport;
                expected = length ? length : target->size;
                written = 0;
                last_write = esp_timer_get_time();
            }
        }
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t firmware_update_write(update_transport_t transport, const void *data, size_t length)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (owner == transport) {
        err = length > expected - written ? ESP_ERR_INVALID_SIZE : esp_ota_write(handle, data, length);
        if (err == ESP_OK) {
            written += length;
            last_write = esp_timer_get_time();
        } else {
            abort_locked();
        }
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t firmware_update_finish(update_transport_t transport)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (owner == transport) {
        if (!written || (transport == UPDATE_NETWORK && written != expected)) {
            abort_locked();
            err = ESP_ERR_INVALID_SIZE;
        } else {
            err = esp_ota_end(handle);
            owner = 0;
            esp_app_desc_t update;
            if (err == ESP_OK) {
                err = esp_ota_get_partition_description(target, &update);
            }
            if (err == ESP_OK &&
                strncmp(update.project_name, esp_app_get_description()->project_name,
                        sizeof(update.project_name)) != 0) {
                err = ESP_ERR_OTA_VALIDATE_FAILED;
            }
            if (err == ESP_OK) {
                err = esp_ota_set_boot_partition(target);
            }
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Staged %u bytes in %s", (unsigned)written, target->label);
                reboot_at = esp_timer_get_time() + 2000000;
            }
        }
    }
    xSemaphoreGive(lock);
    return err;
}

void firmware_update_abort(update_transport_t transport)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (owner == transport) {
        abort_locked();
    }
    xSemaphoreGive(lock);
}
