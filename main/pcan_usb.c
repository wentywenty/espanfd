#include "candlelight_internal.h"
#include "pcan_usb.h"
#include "ucan.h"
#include "usb_dfu.h"
#include "identity.h"

#include <string.h>
#include "device/usbd_pvt.h"
#include "esp_clk_tree.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"

enum {
    EP_COMMAND_OUT = 0x01, EP_COMMAND_IN = 0x81,
    EP_CAN0_OUT = 0x02, EP_CAN1_OUT = 0x03, EP_CAN_IN = 0x82,
    ENDPOINT_COUNT = 5,
    INTERFACE_LENGTH = 9 + ENDPOINT_COUNT * 7,
    CONFIG_LENGTH = TUD_CONFIG_DESC_LEN + INTERFACE_LENGTH + ESPANFD_DFU_LENGTH,
    MAX_PACKET = 512,
    TX_RECORD_MIN = 20,
    TX_RECORD_MAX = 84,
    RX_TRANSFER_MAX = 96,
    COMMAND_SIZE = 8,
    WINUSB_VENDOR_REQUEST = 0x20,
    WINUSB_DESCRIPTOR_INDEX = 7,
    MS_OS_DESCRIPTOR_LENGTH = 178,
};

enum {
    CMD_RESET = 1, CMD_NORMAL = 2, CMD_LISTEN = 3,
    CMD_NOMINAL_TIMING = 4, CMD_DATA_TIMING = 5,
    CMD_ENABLE_OPTIONS = 0x0b, CMD_DISABLE_OPTIONS = 0x0c,
    CMD_RX_BARRIER = 0x10, CMD_CLOCK = 0x80, CMD_END = 0x3ff,
    CALIBRATION_OPTION = 0x8000,
    STATUS_BARRIER = 0x10, STATUS_PASSIVE = 0x20,
    STATUS_WARNING = 0x40, STATUS_BUS_OFF = 0x80,
};

typedef struct {
    struct gs_device_bittiming nominal;
    struct gs_device_bittiming data;
    bool clock_supported;
} pcan_channel_t;

typedef struct {
    uint8_t data[RX_TRANSFER_MAX];
    uint16_t length;
    uint8_t channel;
    unsigned generation;
} pcan_reply_t;

static pcan_channel_t channels[GS_DEVICE_CHANNEL_COUNT];
static QueueHandle_t replies;
static uint8_t usb_rhport;
static uint16_t packet_size;
static atomic_bool calibration_enabled;
static atomic_bool drain_scheduled;
static atomic_uint last_calibration;
static uint8_t driver_loaded[16];
static CFG_TUSB_MEM_ALIGN uint8_t out_packets[3][MAX_PACKET];
static CFG_TUSB_MEM_ALIGN uint8_t in_packet[RX_TRANSFER_MAX];
static uint8_t tx_records[GS_DEVICE_CHANNEL_COUNT][TX_RECORD_MAX];
static size_t tx_pending[GS_DEVICE_CHANNEL_COUNT];

static const tusb_desc_device_t device = {
    .bLength = sizeof(device),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0210,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = CONFIG_ESPANFD_USB_PCAN_VID,
    .idProduct = CONFIG_ESPANFD_USB_PCAN_PID,
    .bcdDevice = 0x0102,
    .iManufacturer = 1,
    .iProduct = 2,
    .bNumConfigurations = 1,
};

static const char *strings[] = {
    (const char[]){0x09, 0x04}, "espanfd", "espanfd uCAN", NULL, "espanfd Firmware Update",
};

static const uint8_t bos_descriptor[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(MS_OS_DESCRIPTOR_LENGTH, WINUSB_VENDOR_REQUEST),
};

static const uint8_t ms_os_descriptor[] = {
    U16_TO_U8S_LE(10), U16_TO_U8S_LE(0), U32_TO_U8S_LE(0x06030000),
    U16_TO_U8S_LE(MS_OS_DESCRIPTOR_LENGTH),
    U16_TO_U8S_LE(8), U16_TO_U8S_LE(1), 0, 0, U16_TO_U8S_LE(MS_OS_DESCRIPTOR_LENGTH - 10),
    U16_TO_U8S_LE(8), U16_TO_U8S_LE(2), 0, 0, U16_TO_U8S_LE(MS_OS_DESCRIPTOR_LENGTH - 18),
    U16_TO_U8S_LE(20), U16_TO_U8S_LE(3),
    'W', 'I', 'N', 'U', 'S', 'B', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* REG_MULTI_SZ DeviceInterfaceGUIDs, including the extra list terminator. */
    U16_TO_U8S_LE(132), U16_TO_U8S_LE(4), U16_TO_U8S_LE(7), U16_TO_U8S_LE(42),
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0, 't', 0, 'e', 0, 'r', 0, 'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0, 'U', 0, 'I', 0, 'D', 0, 's', 0, 0, 0,
    U16_TO_U8S_LE(80),
    '{', 0, '4', 0, 'F', 0, '0', 0, '4', 0, 'B', 0, 'F', 0, '8', 0, '8', 0, '-', 0, '8', 0, 'E', 0, '2', 0, 'B', 0, '-', 0, '4', 0, 'C', 0, '9', 0, '9', 0,
    '-', 0, 'A', 0, '8', 0, '2', 0, 'D', 0, '-', 0, '4', 0, '0', 0, '6', 0, '9', 0, '7', 0, 'D', 0, '2', 0, '7', 0, 'F', 0, '5', 0, 'E', 0, '1', 0, '}', 0, 0, 0, 0, 0,
};
_Static_assert(sizeof(ms_os_descriptor) == MS_OS_DESCRIPTOR_LENGTH, "MS OS descriptor length");

const uint8_t *tud_descriptor_bos_cb(void)
{
    return bos_descriptor;
}

#define BULK_ENDPOINT(address, size) \
    7, TUSB_DESC_ENDPOINT, address, TUSB_XFER_BULK, U16_TO_U8S_LE(size), 0
#define PCAN_CONFIGURATION(size) \
    TUD_CONFIG_DESCRIPTOR(1, 1 + ESPANFD_DFU_INTERFACES, 0, CONFIG_LENGTH, 0, 100), \
    9, TUSB_DESC_INTERFACE, 0, 0, ENDPOINT_COUNT, TUSB_CLASS_VENDOR_SPECIFIC, 0, 0, 0, \
    BULK_ENDPOINT(EP_COMMAND_OUT, size), BULK_ENDPOINT(EP_COMMAND_IN, size), \
    BULK_ENDPOINT(EP_CAN0_OUT, size), BULK_ENDPOINT(EP_CAN1_OUT, size), \
    BULK_ENDPOINT(EP_CAN_IN, size), \
    ESPANFD_DFU_DESCRIPTOR(1, 3)

static const uint8_t fs_config[] = {PCAN_CONFIGURATION(64)};
#if TUD_OPT_HIGH_SPEED
static const uint8_t hs_config[] = {PCAN_CONFIGURATION(MAX_PACKET)};
#endif

static uint8_t firmware_info[36] = {
    36, 0, 2, 0, 0, 0, 0, 0, 1, 2, 0, 0,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0, 0, 0, 0, 0, 0, 0, 0,
    EP_COMMAND_OUT, EP_COMMAND_IN, EP_CAN0_OUT, EP_CAN1_OUT, EP_CAN_IN,
};

static uint16_t read_le16(const uint8_t *data)
{
    return data[0] | ((uint16_t)data[1] << 8);
}

static void encode_event(uint8_t *data, uint16_t type, uint64_t timestamp, uint16_t value)
{
    memset(data, 0, 16);
    data[0] = 16;
    data[2] = type;
    data[3] = type >> 8;
    for (unsigned i = 0; i < 8; i++) {
        data[4 + i] = timestamp >> (8 * i);
    }
    data[12] = value;
    data[13] = value >> 8;
}

static void enqueue_status(const adapter_ctx_t *ctx, uint8_t status)
{
    pcan_reply_t reply = {
        .length = 16, .channel = ctx->index, .generation = atomic_load(&ctx->generation),
    };
    encode_event(reply.data, 3, esp_timer_get_time(), ctx->index | status);
    xQueueSend(replies, &reply, 0);
}

void espanfd_pcan_receive(const struct gs_host_frame *frame, unsigned generation)
{
    if (frame->echo_id != GS_HOST_FRAME_ECHO_ID_RX) {
        return;
    }
    pcan_reply_t reply = {.channel = frame->channel, .generation = generation};
    if (frame->can_id & CAN_ERR_FLAG) {
        uint8_t status = 0;
        if (frame->can_id & CAN_ERR_BUSOFF) {
            status = STATUS_BUS_OFF;
        } else if (frame->data[1] & (CAN_ERR_CRTL_RX_PASSIVE | CAN_ERR_CRTL_TX_PASSIVE)) {
            status = STATUS_PASSIVE;
        } else if (frame->data[1] & (CAN_ERR_CRTL_RX_WARNING | CAN_ERR_CRTL_TX_WARNING)) {
            status = STATUS_WARNING;
        }
        encode_event(reply.data, 3, esp_timer_get_time(), frame->channel | status);
        reply.length = 16;
    } else {
        ucan_tx_t message = {.frame = *frame};
        reply.length = ucan_encode_rx(reply.data, sizeof(reply.data) - 4, &message,
                                      esp_timer_get_time(), false);
    }
    if (reply.length) {
        xQueueSend(replies, &reply, 0);
    }
}

static struct gs_device_bittiming decode_timing(const uint8_t *command, bool data_phase)
{
    return (struct gs_device_bittiming){
        .phase_seg1 = 1 + (command[5] & (data_phase ? 0x1f : 0xff)),
        .phase_seg2 = 1 + (command[4] & (data_phase ? 0x0f : 0x7f)),
        .sjw = 1 + (command[3] & (data_phase ? 0x0f : 0x7f)),
        .brp = 1 + (read_le16(command + 6) & 0x3ff),
    };
}

static void set_mode(adapter_ctx_t *ctx, uint16_t opcode)
{
    const pcan_channel_t *channel = &channels[ctx->index];
    candlelight_twai_lock();
    if (opcode == CMD_RESET) {
        if (!atomic_load(&ctx->network_owned)) {
            candlelight_twai_stop_and_delete(ctx);
        }
    } else if (channel->clock_supported && channel->nominal.brp) {
        candlelight_twai_stop_and_delete(ctx);
        atomic_store(&ctx->network_owned, false);
        ctx->requested_bittiming = channel->nominal;
        ctx->requested_data_bittiming = channel->data;
        ctx->requested_mode = (struct gs_device_mode){
            .mode = GS_CAN_MODE_START,
            .flags = (opcode == CMD_LISTEN ? GS_CAN_MODE_LISTEN_ONLY : 0) |
                     (channel->data.brp ? GS_CAN_MODE_FD : 0),
        };
        if (candlelight_twai_init_and_start(ctx) == ESP_OK) {
            enqueue_status(ctx, 0);
        }
    }
    candlelight_twai_unlock();
}

static void receive_commands(const uint8_t *data, size_t length)
{
    while (length >= COMMAND_SIZE) {
        uint16_t header = read_le16(data);
        uint16_t opcode = header & 0x3ff;
        unsigned channel = header >> 12;
        if (opcode == CMD_END) {
            break;
        }
        if (channel < GS_DEVICE_CHANNEL_COUNT) {
            switch (opcode) {
            case CMD_RESET:
            case CMD_NORMAL:
            case CMD_LISTEN:
                set_mode(&g_channels[channel], opcode);
                break;
            case CMD_NOMINAL_TIMING:
                channels[channel].nominal = decode_timing(data, false);
                channels[channel].data = (struct gs_device_bittiming){0};
                break;
            case CMD_DATA_TIMING:
                channels[channel].data = decode_timing(data, true);
                break;
            case CMD_CLOCK:
                channels[channel].clock_supported = data[2] == 0;
                break;
            case CMD_ENABLE_OPTIONS:
            case CMD_DISABLE_OPTIONS:
                if (read_le16(data + 6) & CALIBRATION_OPTION) {
                    atomic_store(&calibration_enabled, opcode == CMD_ENABLE_OPTIONS);
                }
                break;
            case CMD_RX_BARRIER:
                enqueue_status(&g_channels[channel], STATUS_BARRIER);
                break;
            default:
                break;
            }
        }
        data += COMMAND_SIZE;
        length -= COMMAND_SIZE;
    }
}

static void receive_frames(unsigned channel, const uint8_t *data, size_t length)
{
    uint8_t *record = tx_records[channel];
    size_t *pending = &tx_pending[channel];
    bool short_packet = length < packet_size;
    while (length) {
        size_t expected = *pending < 2 ? 2 : read_le16(record);
        size_t count = TU_MIN(length, expected - *pending);
        memcpy(record + *pending, data, count);
        *pending += count;
        data += count;
        length -= count;
        if (*pending < expected) {
            continue;
        }
        if (expected == 2) {
            size_t record_size = read_le16(record);
            if (record_size < TX_RECORD_MIN || record_size > TX_RECORD_MAX || (record_size & 3)) {
                *pending = 0;
                return;
            }
            continue;
        }
        ucan_tx_t message;
        if (ucan_decode_tx(record, expected, &message) && message.frame.channel == channel) {
            adapter_ctx_t *ctx = &g_channels[channel];
            candlelight_twai_lock();
            if (!atomic_load(&ctx->network_owned)) {
                candlelight_twai_send_frame(ctx, &message.frame);
            }
            candlelight_twai_unlock();
        }
        *pending = 0;
    }
    if (short_packet) {
        *pending = 0;
    }
}

static void pcan_init(void)
{
}

static void pcan_reset(uint8_t rhport)
{
    packet_size = 0;
    atomic_store(&calibration_enabled, false);
    atomic_store(&last_calibration, 0);
    memset(tx_pending, 0, sizeof(tx_pending));
    for (unsigned channel = 0; channel < GS_DEVICE_CHANNEL_COUNT; channel++) {
        set_mode(&g_channels[channel], CMD_RESET);
        channels[channel] = (pcan_channel_t){.clock_supported = true};
    }
    xQueueReset(replies);
}

static uint16_t pcan_open(uint8_t rhport, const tusb_desc_interface_t *interface, uint16_t length)
{
    if (interface->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC ||
        interface->bInterfaceNumber != 0 || interface->bNumEndpoints != ENDPOINT_COUNT ||
        length < INTERFACE_LENGTH) {
        return 0;
    }
    const uint8_t *descriptor = (const uint8_t *)interface + interface->bLength;
    for (unsigned i = 0; i < ENDPOINT_COUNT; i++, descriptor += 7) {
        const tusb_desc_endpoint_t *endpoint = (const tusb_desc_endpoint_t *)descriptor;
        if (!usbd_edpt_open(rhport, endpoint)) {
            return 0;
        }
        packet_size = tu_edpt_packet_size(endpoint);
    }
    for (unsigned i = 0; i < 3; i++) {
        usbd_edpt_xfer(rhport, EP_COMMAND_OUT + i, out_packets[i], packet_size, false);
    }
    usb_rhport = rhport;
    return INTERFACE_LENGTH;
}

static bool pcan_xfer(uint8_t rhport, uint8_t endpoint, xfer_result_t result, uint32_t length)
{
    if (endpoint < EP_COMMAND_OUT || endpoint > EP_CAN1_OUT) {
        return true;
    }
    uint8_t *buffer = out_packets[endpoint - EP_COMMAND_OUT];
    if (endpoint == EP_COMMAND_OUT) {
        if (result == XFER_RESULT_SUCCESS) {
            receive_commands(buffer, length);
        }
    } else if (result == XFER_RESULT_SUCCESS) {
        receive_frames(endpoint - EP_CAN0_OUT, buffer, length);
    } else {
        tx_pending[endpoint - EP_CAN0_OUT] = 0;
    }
    return usbd_edpt_xfer(rhport, endpoint, buffer, packet_size, false);
}

static bool calibration_due(uint32_t now)
{
    return atomic_load(&calibration_enabled) && now - atomic_load(&last_calibration) >= 1000000;
}

static void drain_replies(void *arg)
{
    atomic_store(&drain_scheduled, false);
    if (!packet_size || !tud_mounted()) {
        return;
    }
    uint8_t rhport = usb_rhport;
    if (!usbd_edpt_claim(rhport, EP_CAN_IN)) {
        return;
    }
    size_t length = 0;
    uint64_t now = esp_timer_get_time();
    if (calibration_due(now)) {
        encode_event(in_packet, 0x100, now, (now / 1000) & 0x7ff);
        length = 16;
        atomic_store(&last_calibration, (uint32_t)now);
    } else {
        pcan_reply_t reply;
        while (xQueueReceive(replies, &reply, 0) == pdTRUE) {
            if (atomic_load(&g_channels[reply.channel].generation) == reply.generation) {
                length = reply.length;
                memcpy(in_packet, reply.data, length);
                break;
            }
        }
    }
    if (length) {
        /* A short last packet completes the host's bulk read at full speed. */
        size_t padding = (length + 4) % packet_size == 0 ? 8 : 4;
        memset(in_packet + length, 0, padding);
        usbd_edpt_xfer(rhport, EP_CAN_IN, in_packet, length + padding, false);
    } else {
        usbd_edpt_release(rhport, EP_CAN_IN);
    }
}

static void schedule_drain(void *arg)
{
    if ((uxQueueMessagesWaiting(replies) || calibration_due(esp_timer_get_time())) &&
        !atomic_exchange(&drain_scheduled, true)) {
        usbd_defer_func(drain_replies, NULL, false);
    }
}

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request)
{
    if (request->bmRequestType == 0xc0 && request->bRequest == WINUSB_VENDOR_REQUEST &&
        request->wValue == 0 && request->wIndex == WINUSB_DESCRIPTOR_INDEX) {
        return stage != CONTROL_STAGE_SETUP ||
               tud_control_xfer(rhport, request, (void *)ms_os_descriptor, sizeof(ms_os_descriptor));
    }
    if (request->wIndex || request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_OTHER) {
        return false;
    }
    if (request->bmRequestType_bit.direction == TUSB_DIR_IN &&
        request->bRequest == 0 && request->wValue == 1) {
        return stage != CONTROL_STAGE_SETUP ||
               tud_control_xfer(rhport, request, firmware_info, sizeof(firmware_info));
    }
    if (request->bmRequestType_bit.direction == TUSB_DIR_OUT &&
        request->bRequest == 2 && request->wValue == 5 &&
        request->wLength == sizeof(driver_loaded)) {
        return stage != CONTROL_STAGE_SETUP ||
               tud_control_xfer(rhport, request, driver_loaded, sizeof(driver_loaded));
    }
    return false;
}

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count)
{
    static const usbd_class_driver_t driver = {
        .name = "uCAN",
        .init = pcan_init,
        .reset = pcan_reset,
        .open = pcan_open,
        .control_xfer_cb = tud_vendor_control_xfer_cb,
        .xfer_cb = pcan_xfer,
    };
    *count = 1;
    return &driver;
}

esp_err_t candlelight_init_usb(void)
{
    static char serial[24];
    espanfd_identity_serial(serial, sizeof(serial));
    strings[3] = serial;
    uint32_t clock = 0;
    esp_err_t err = esp_clk_tree_src_get_freq_hz(TWAI_CLK_SRC_DEFAULT,
                                               ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &clock);
    if (err != ESP_OK || clock != 80000000) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    replies = xQueueCreate(128, sizeof(pcan_reply_t));
    if (!replies) {
        return ESP_ERR_NO_MEM;
    }
    for (unsigned channel = 0; channel < GS_DEVICE_CHANNEL_COUNT; channel++) {
        channels[channel].clock_supported = true;
    }
    tinyusb_config_t config = TINYUSB_DEFAULT_CONFIG(espanfd_dfu_usb_event);
    config.descriptor.device = &device;
    config.descriptor.string = strings;
    config.descriptor.string_count = sizeof(strings) / sizeof(strings[0]);
    config.descriptor.full_speed_config = fs_config;
#if TUD_OPT_HIGH_SPEED
    config.descriptor.high_speed_config = hs_config;
#endif
    err = tinyusb_driver_install(&config);
    if (err != ESP_OK) {
        return err;
    }
    const esp_timer_create_args_t drain_args = {
        .callback = schedule_drain,
        .name = "pcan_usb_drain",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t drain_timer;
    err = esp_timer_create(&drain_args, &drain_timer);
    return err == ESP_OK ? esp_timer_start_periodic(drain_timer, 1000) : err;
}
