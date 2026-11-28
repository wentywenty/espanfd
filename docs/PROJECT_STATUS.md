# espanfd Project Status

## Delivered

The project is an ESP32-S31-Function-CoreBoard-1 gateway built with ESP-IDF
6.3. It contains two TWAI-FD channels, USB `gs_usb`, a CDC-ACM maintenance
interface, RoboParty Wi-Fi station mode, YT8531 Ethernet, an HTTP status page,
and a bidirectional Cannelloni UDP bridge on the wired interface.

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

Cannelloni UDP v2 uses port `20000` for CAN0 and `20001` for CAN1. See the
[README](../README.md#cannelloni-over-ethernet) for peer configuration and
Linux setup. Classic CAN at 500 kbit/s is the default for VP230. CAN-FD
can be enabled for hardware with a suitable transceiver.

On the S31, valid v2 datagrams from the configured Jetson independently
started both channels. Invalid version, truncated frame, and Wi-Fi ingress
checks did not start a channel. Physical frame exchange with the upstream
Cannelloni client remains unverified.

The 16 MiB layout reserves two 3 MiB OTA app slots. Firmware update via
network OTA and USB DFU remains pending.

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
