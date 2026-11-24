| Supported Targets | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | -------- | -------- | -------- | -------- | --------- |

# espanfd

ESP32-S31 USB-CAN-FD gateway project. The first firmware baseline is Espressif's
official `usb_twai_adapter` example, which exposes the S31 TWAI-FD controller
through the `gs_usb` protocol.

## Current baseline

- Target: `esp32s31`
- USB protocol: `gs_usb`
- CAN-FD controller: TWAI-FD
- Channel 0: TX `GPIO4` (J2 pin 32), RX `GPIO43` (J2 pin 17)
- Channel 1: TX `GPIO44` (J2 pin 18), RX `GPIO45` (J2 pin 15)
- Transceiver: external CAN-FD transceiver required

Build and flash with ESP-IDF 6.3 or newer:

```bash
idf.py set-target esp32s31
idf.py build
idf.py -p COM110 flash
```

The read-only maintenance page is available at `http://192.168.4.1/`
over the `espanfd-S31` Wi-Fi AP. On Ethernet, the board requests an IPv4
address by DHCP and logs the maintenance URL once it receives an address.
The onboard YT8531 uses GPIO5 for MDC, so keep the CAN RX line off GPIO5.

## Hardware

Connect each TWAI controller to a CAN-FD transceiver. The ESP32-S31 has CAN-FD
controllers but does not provide CANH/CANL electrical signaling by itself.

This example turns an ESP chip into a USB-CAN adapter compatible with the Linux `gs_usb` driver. After flashing, the board appears on the host as a CAN network interface and forwards frames between USB and the TWAI bus. CAN FD is enabled on chips that support TWAI FD.

## Hardware Required

- An ESP development board with USB device support and TWAI support.
- A TWAI FD capable chip is required for CAN FD operation.
- An external transceiver rated for CAN FD with ESP32-compatible logic levels.
- A USB cable and jumper wires.

## Hardware Setup

Connect the ESP board to a TWAI transceiver:

```
ESP Pin       Transceiver    TWAI Bus
-------       -----------    --------
GPIO4 (TX) -> CTX
GPIO43 (RX) <- CRX
GND        -> GND
              TWAI_H      -> TWAI_H
              TWAI_L      -> TWAI_L
```

## Configure the Project

The example uses the following defaults:

Use the channel pin assignments above for TX and RX. Each channel needs its
own CAN-FD transceiver and can be configured separately by the USB host.
To change the pin assignments, edit [candlelight_main.c](main/candlelight_main.c).

## Build and Flash

```bash
idf.py -p PORT flash monitor
```

## Use on Linux

After plugging the board into a Linux host via the chip's native USB device port, confirm the device enumerates (OpenMoko candleLight VID/PID so the in-tree `gs_usb` driver binds):

```bash
lsusb
# Bus 001 Device 011: ID 1d50:606f OpenMoko, Inc. Geschwister Schneider CAN adapter
```

Then check that a CAN interface appears:

```bash
ip link show
```

Bring the interface up, then use standard SocketCAN tools:

```bash
sudo ip link set can0 up type can bitrate 500000 dbitrate 2000000 fd on
candump can0
cansend can0 123##1DEADBEEF
```

For classic CAN only, omit the FD options:

```bash
sudo ip link set can0 up type can bitrate 500000
```

Monitor CAN frames transaction:

```bash
candump can0 -ex
```

Which should print the frames you have send or received like (where TX/RX shows directions):
```
~$ candump can0 -ex
    can0  TX B -  123  [04]  DE AD BE EF
    can0  RX - -  0B7  [04]  60 88 DE 53
    can0  RX - -  09D  [16]  8B A9 E4 1E 2E 07 13 58 8B A9 E4 1E 2E 07 13 58
```

Or monitor transactions from `wireshark`, it will show both send and echo frames:

![Wireshark CAN0 capture](wireshark_can0_snap.png)

Bring the interface down when finished:

```bash
sudo ip link set can0 down
```
