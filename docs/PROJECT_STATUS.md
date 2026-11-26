# espanfd Project Status

## Delivered

The project is an ESP32-S31-Function-CoreBoard-1 gateway built with ESP-IDF
6.3. It contains two TWAI-FD channels, USB `gs_usb`, a CDC-ACM maintenance
interface, RoboParty Wi-Fi station mode, YT8531 Ethernet, an HTTP status page,
and an Ethernet UDP-to-CAN test bridge.

The USB device is composite. Linux binds `gs_usb` to the vendor interface and
`cdc_acm` to the maintenance interface. The tested device exposes `can0`,
`can1`, and `/dev/ttyACM0` through one USB connection.

## Pin assignment

| Channel | TX | RX | Function-CoreBoard-1 header |
| --- | ---: | ---: | --- |
| CAN0 | GPIO4 | GPIO43 | J2 pin 32 / J2 pin 17 |
| CAN1 | GPIO44 | GPIO45 | J2 pin 18 / J2 pin 15 |

GPIO5 and GPIO6 belong to the YT8531 MDC/MDIO interface. They are not used for
CAN.

## Network interfaces

The firmware joins the existing Wi-Fi network with the following credentials.

```text
SSID: RoboParty
Password: jujujuju
```

Both Wi-Fi and Ethernet use DHCP. The firmware prints the assigned addresses
in the serial log with `Wi-Fi maintenance:` and `Ethernet maintenance:`. The
same HTTP status page is available on either address at `/` and `/api/status`.

UDP port `3333` accepts packed `gs_host_frame` packets. The `channel` field
selects CAN0 or CAN1. The current bridge starts classic CAN at 500 kbit/s and
rejects the CAN-FD flag because the validated VP230 transceivers are classic
CAN only.

## USB maintenance command

Open the CDC-ACM port and send:

```text
status
```

The response contains the current Wi-Fi and Ethernet IPv4 addresses and the
enabled or stopped state of both CAN channels.

## Validation record

- ESP32-S31 ROM identification completed with `esptool`.
- ESP-IDF `esp32s31` target compiled successfully.
- Firmware flashed to the connected S31 board with verified flash hashes.
- Wired Ethernet DHCP and HTTP status access verified.
- RoboParty Wi-Fi station association and DHCP verified.
- Linux Jetson host enumerated `gs_usb` and CDC-ACM together.
- Linux host exposed `can0`, `can1`, and `/dev/ttyACM0` from one USB cable.
- VP230 path was tested as classic CAN at 500 kbit/s.

Physical CAN frame exchange requires another active CAN node, correct CANH/CANL
wiring, and 120 ohm termination at both ends of the bus. CAN-FD validation
requires CAN-FD-rated transceivers.

## Build and flash

See the root [README](../README.md) for environment setup, target selection,
build, flash, SocketCAN commands, and network access.
