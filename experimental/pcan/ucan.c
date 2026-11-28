#include "ucan.h"

#include <string.h>

enum {
    RX_TYPE = 0x0001, TX_TYPE = 0x1000,
    TX_HEADER = 20, RX_HEADER = 28,
    RTR = 0x01, EXT_ID = 0x02, LOOPED_BACK = 0x04, SINGLE_SHOT = 0x08,
    FD = 0x10, BRS = 0x20, ESI = 0x40, SELF_RECEIVE = 0x80,
};

#define ID_11 UINT32_C(0x7ff)
#define ID_29 UINT32_C(0x1fffffff)

static uint32_t read_le(const uint8_t *bytes, size_t width)
{
    uint32_t value = 0;
    for (size_t i = 0; i < width; ++i) {
        value |= (uint32_t)bytes[i] << (8 * i);
    }
    return value;
}

static void write_le(uint8_t *bytes, size_t width, uint32_t value)
{
    for (size_t i = 0; i < width; ++i) {
        bytes[i] = value >> (8 * i);
    }
}

static size_t payload_length(unsigned dlc, bool fd, bool rtr)
{
    static const uint8_t lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    return rtr ? 0 : lengths[!fd && dlc > 8 ? 8 : dlc];
}

size_t ucan_decode_tx(const uint8_t *packet, size_t length, ucan_tx_t *out)
{
    if (length < TX_HEADER || read_le(packet + 2, 2) != TX_TYPE) {
        return 0;
    }
    size_t size = read_le(packet, 2);
    unsigned channel = packet[12] & 15U;
    unsigned dlc = packet[12] >> 4;
    uint32_t flags = read_le(packet + 14, 2);
    uint32_t id = read_le(packet + 16, 4);
    bool fd = flags & FD;
    bool rtr = flags & RTR;
    size_t payload = payload_length(dlc, fd, rtr);
    if (channel > 1 || (size & 3U) || size > length || size < TX_HEADER + payload ||
        id > (flags & EXT_ID ? ID_29 : ID_11) || (fd && rtr) ||
        (!fd && (flags & (BRS | ESI)))) {
        return 0;
    }

    *out = (ucan_tx_t){
        .frame = {
            .can_id = id | (flags & EXT_ID ? CAN_EFF_FLAG : 0) | (rtr ? CAN_RTR_FLAG : 0),
            .can_dlc = !fd && dlc > 8 ? 8 : dlc,
            .channel = channel,
            .flags = (fd ? GS_CAN_FLAG_FD : 0) | (flags & BRS ? GS_CAN_FLAG_BRS : 0) |
                     (flags & ESI ? GS_CAN_FLAG_ESI : 0),
        },
        .tag_low = read_le(packet + 4, 4),
        .tag_high = read_le(packet + 8, 4),
        .client = packet[13],
        .single_shot = !!(flags & SINGLE_SHOT),
        .self_receive = !!(flags & SELF_RECEIVE),
    };
    memcpy(out->frame.data, packet + TX_HEADER, payload);
    return size;
}

size_t ucan_encode_rx(uint8_t *packet, size_t capacity,
                      const ucan_tx_t *message, uint64_t timestamp_us, bool looped_back)
{
    const struct gs_host_frame *frame = &message->frame;
    bool fd = frame->flags & GS_CAN_FLAG_FD;
    bool rtr = frame->can_id & CAN_RTR_FLAG;
    bool extended = frame->can_id & CAN_EFF_FLAG;
    uint32_t id = frame->can_id & ~(CAN_EFF_FLAG | CAN_RTR_FLAG);
    if (frame->channel > 1 || frame->can_dlc > (fd ? 15 : 8) ||
        id > (extended ? ID_29 : ID_11) || (fd && rtr)) {
        return 0;
    }
    size_t payload = payload_length(frame->can_dlc, fd, rtr);
    size_t size = (RX_HEADER + payload + 3U) & ~3U;
    if (capacity < size) {
        return 0;
    }

    uint32_t flags = (rtr ? RTR : 0) | (extended ? EXT_ID : 0) | (fd ? FD : 0) |
                     (fd && (frame->flags & GS_CAN_FLAG_BRS) ? BRS : 0) |
                     (fd && (frame->flags & GS_CAN_FLAG_ESI) ? ESI : 0) |
                     (looped_back ? LOOPED_BACK : 0);
    memset(packet, 0, size);
    write_le(packet, 2, size);
    write_le(packet + 2, 2, RX_TYPE);
    write_le(packet + 4, 4, timestamp_us);
    write_le(packet + 8, 4, timestamp_us >> 32);
    write_le(packet + 12, 4, message->tag_low);
    write_le(packet + 16, 4, message->tag_high);
    packet[20] = (frame->can_dlc << 4) | frame->channel;
    packet[21] = message->client;
    write_le(packet + 22, 2, flags);
    write_le(packet + 24, 4, id);
    memcpy(packet + RX_HEADER, frame->data, payload);
    return size;
}
