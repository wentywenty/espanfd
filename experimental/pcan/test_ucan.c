#include "ucan.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    /* Channel 1, DLC 9 (12 bytes), extended CAN-FD with BRS and ESI. */
    const uint8_t tx[] = {
        32, 0, 0, 0x10, 0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0,
        0x91, 7, 0x72, 0, 0x45, 0x23, 1, 0,
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
    };
    const uint8_t expected[] = {
        40, 0, 1, 0, 8, 7, 6, 5, 4, 3, 2, 1,
        0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0,
        0x91, 7, 0x72, 0, 0x45, 0x23, 1, 0,
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
    };
    ucan_tx_t message;
    for (size_t n = 0; n < sizeof(tx); ++n) {
        assert(ucan_decode_tx(tx, n, &message) == 0);
    }
    assert(ucan_decode_tx(tx, sizeof(tx), &message) == sizeof(tx));
    assert(message.frame.can_id == (CAN_EFF_FLAG | 0x12345U));
    assert(message.frame.flags == (GS_CAN_FLAG_FD | GS_CAN_FLAG_BRS | GS_CAN_FLAG_ESI));

    uint8_t rx[96];
    assert(ucan_encode_rx(rx, sizeof(expected) - 1, &message, 0, false) == 0);
    assert(ucan_encode_rx(rx, sizeof(rx), &message, UINT64_C(0x0102030405060708), false) == sizeof(expected));
    assert(memcmp(rx, expected, sizeof(expected)) == 0);

    uint8_t rtr[20] = {20, 0, 0, 0x10, [12] = 0x80, [14] = 1, [16] = 0x23, [17] = 1};
    assert(ucan_decode_tx(rtr, sizeof(rtr), &message) == sizeof(rtr));
    assert(message.frame.can_id == (CAN_RTR_FLAG | 0x123U));
    assert(message.frame.can_dlc == 8 && message.frame.flags == 0);
    assert(ucan_encode_rx(rx, sizeof(rx), &message, 0, false) == 28);
    rtr[14] |= 0x10;
    assert(ucan_decode_tx(rtr, sizeof(rtr), &message) == 0);
    rtr[14] = 1;
    rtr[12] = 0x82;
    assert(ucan_decode_tx(rtr, sizeof(rtr), &message) == 0);
}
