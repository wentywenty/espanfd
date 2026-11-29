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
checks did not start a channel. Upstream Cannelloni 2.1.3 at revision
`348958e` transferred 200 64-byte CAN-FD frames per direction through
Ethernet and the wired CAN bench. All sequence numbers and payloads matched,
with no duplicates or losses observed.

The PCAN-Gateway UDP bridge uses ports `21000` and `21001`. An independent
UDP test client verified 100 classic CAN and 100 64-byte CAN-FD/BRS frames
in each direction, including standard and extended IDs. PEAK Virtual
PCAN-Gateway interoperability remains open.

With both UDP protocols enabled, 100 CAN-FD/BRS frames were injected on
each channel, alternating the ingress protocol. The opposite channel
returned all 100 frames on each protocol with matching payloads.

The 16 MiB layout provides two 3 MiB application slots for USB DFU and
network OTA. Both write and validate the inactive slot before selecting
it for boot. See the [firmware update commands](../README.md#firmware-updates).
On the S31 bench, Linux `dfu-util` 0.11 updated the default and experimental
PCAN USB builds. Ethernet and Wi-Fi uploads each rebooted into the other
slot. The HTTP endpoint rejected an invalid token and a malformed image.
The network update tool checks both the running slot and its boot confirmation
through `/api/status` before reporting success.
First-boot rollback was verified by restarting a test image in `ota_1`
before it confirmed startup. The bootloader returned to `ota_0`, and
HTTP status access recovered over both Ethernet and Wi-Fi.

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
- The experimental `CAFE:4031` USB build transferred 100 classic CAN
  and 100 64-byte CAN-FD/BRS frames per direction over the wired CAN
  bench using a Linux uCAN test client.
- VP230 path was tested as classic CAN at 500 kbit/s.
- Concurrent gs_usb loopback delivered all 2,000 local FD frames per
  channel. Each channel also received the peer channel's 2,000 frames.
- With controller loopback disabled, each bench channel sent 15,000
  64-byte CAN-FD frames to the other at 500 kbit/s arbitration and
  2 Mbit/s data rate in about 31.4 seconds. All sequence numbers and
  payloads matched. No duplicate frames, send queue exhaustion, or USB
  re-enumeration occurred.
- At the same bit rates, a 38.2-second two-channel run delivered 48,000
  frames across the wired bench. Each direction carried 6,000 classic
  CAN frames and 18,000 CAN-FD frames, with standard and extended IDs,
  4 to 64 byte payloads, and both BRS settings for FD. Sequence numbers,
  payloads, and frame formats all matched. No duplicates, CAN errors,
  send queue exhaustion, or USB re-enumeration occurred.
- With one channel configured for classic CAN and the other for CAN-FD,
  both channels exchanged 2,000 classic frames per direction at 500 kbit/s.
  Swapping the configurations repeated the result for a total of 8,000
  frames with matching payloads and no USB re-enumeration.
- The four Ethernet UDP endpoints rejected 82,002 malformed, truncated,
  oversized, and random datagrams while 320 concurrent status requests
  completed successfully. The device stayed online without a restart.

Physical CAN frame exchange requires another active CAN node, correct CANH/CANL
wiring, and 120 ohm termination at both ends of the bus. Independent
bus load and transceiver qualification still require confirmed
CAN-FD-rated parts and an external test peer on each bus.

## Build and flash

See the root [README](../README.md) for environment setup, target selection,
build, flash, SocketCAN commands, and network access.

## Closeout

The controlled bench validation is complete for the supplied board and
Jetson host. The repository is ready to hand off for hardware qualification.
The remaining items depend on equipment that was not connected during this
run: Windows PCAN-View, PEAK Virtual PCAN-Gateway, and separate CAN-FD
nodes on each bus.
