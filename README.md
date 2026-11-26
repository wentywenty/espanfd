# espanfd

`espanfd` is an ESP32-S31 USB-CAN-FD gateway for the official
ESP32-S31-Function-CoreBoard-1. It uses Espressif ESP-IDF, TinyUSB, the
`gs_usb` protocol, and the S31 TWAI-FD controllers.

The firmware provides:

- Two independent CAN-FD channels
- USB device mode compatible with Linux SocketCAN `gs_usb`
- Wi-Fi station connection to the RoboParty network with a read-only maintenance page
- Gigabit Ethernet through the onboard YT8531 PHY
- DHCP address reporting over the serial log
- HTTP status endpoint at `/api/status`

The CAN controllers require external CAN-FD transceivers. The ESP32-S31 pins
are logic-level TX/RX signals and are not CANH/CANL electrical bus signals.

## Hardware

This project targets the `ESP32-S31-Function-CoreBoard-1` with the onboard
YT8531 Ethernet PHY.

| Channel | ESP TX | ESP RX | Board header |
| --- | ---: | ---: | --- |
| CAN 0 | GPIO4 | GPIO43 | J2 pin 32 / J2 pin 17 |
| CAN 1 | GPIO44 | GPIO45 | J2 pin 18 / J2 pin 15 |

Connect each channel to its own CAN-FD transceiver. Connect the transceiver
logic supply and ground according to its datasheet, then connect CANH, CANL,
and the required bus termination resistors.

The Ethernet PHY uses GPIO5 for MDC and GPIO6 for MDIO. Do not reuse GPIO5 for
CAN. The board uses RGMII for the YT8531 connection, so the Ethernet pins are
occupied by the board design.

## Prerequisites

- ESP32-S31-Function-CoreBoard-1
- ESP-IDF 6.3 or newer with the `esp32s31` target tools installed
- USB cable connected to the board's USB Serial/JTAG port
- A CAN-FD transceiver for each enabled channel

The repository was built and flashed with Espressif's ESP-IDF master branch
containing the `esp32s31` target. For a local ESP-IDF checkout:

```powershell
git clone https://github.com/espressif/esp-idf.git D:\env\esp-idf
cd D:\env\esp-idf
cmd /c install.bat esp32s31
```

Activate the environment in each new terminal:

```powershell
cmd /c D:\env\esp-idf\export.bat
```

## Build

Clone this repository and select the S31 target:

```powershell
git clone https://github.com/wentywenty/espanfd.git D:\GitHub\espanfd
cd D:\GitHub\espanfd
cmd /c "call D:\env\esp-idf\export.bat && idf.py set-target esp32s31"
```

Build the firmware:

```powershell
cmd /c "call D:\env\esp-idf\export.bat && idf.py build"
```

The application image is generated at `build/usb_twai_adapter.bin`.

## Flash

Replace `COM110` with the port assigned by Windows or Linux:

```powershell
cmd /c "call D:\env\esp-idf\export.bat && idf.py -p COM110 flash"
```

To flash and view the serial log in one command:

```powershell
cmd /c "call D:\env\esp-idf\export.bat && idf.py -p COM110 flash monitor"
```

The firmware can also be flashed directly with `esptool` using the generated
`build/flash_args` file:

```powershell
cd build
python -m esptool --chip esp32s31 --port COM110 write-flash "@flash_args"
```

## USB-CAN-FD

The USB device is a composite device with `gs_usb` and a CDC-ACM maintenance
port. On Linux, find the CDC port
port under `/dev/serial/by-id/` or `/dev/ttyACM*`. Open it in a serial
terminal and send `status` followed by Enter to read the Wi-Fi and Ethernet
IPv4 addresses and the enable state of CAN0 and CAN1.

The device identifies as the OpenMoko-compatible `gs_usb` device
`VID:PID 1d50:606f`. On Linux, install the SocketCAN utilities and confirm
that both channels are present:

```bash
lsusb
ip link show
```

Configure channel 0 for classic CAN:

```bash
sudo ip link set can0 up type can bitrate 500000
candump can0
```

Configure channel 0 for CAN-FD with a 500 kbit/s arbitration phase and a
2 Mbit/s data phase:

```bash
sudo ip link set can0 up type can bitrate 500000 dbitrate 2000000 fd on
candump can0
cansend can0 123##1DEADBEEF
```

Channel 1 is exposed as `can1` by SocketCAN and uses the same commands:

```bash
sudo ip link set can1 up type can bitrate 500000 dbitrate 2000000 fd on
candump can1
```

Stop the interfaces when finished:

```bash
sudo ip link set can0 down
sudo ip link set can1 down
```

The Linux USB device exposes two SocketCAN interfaces and one CDC maintenance
port. The CDC port accepts the `status` command and returns the Wi-Fi address,
Ethernet address, and CAN channel states.

## Web maintenance page

The firmware connects to an existing Wi-Fi network as a station:

```text
SSID: RoboParty
Password: jujujuju
Address: DHCP address printed in the serial log
```

The page refreshes the gateway status once per second. The JSON endpoint is:

```text
http://<wifi-dhcp-address>/api/status
```

When Wi-Fi connects, the station requests an IPv4 address through DHCP. The
serial log prints the address in this form:

```text
Wi-Fi maintenance: http://10.0.0.25/
```

When an Ethernet cable is connected, the YT8531 interface also requests an
IPv4 address through DHCP. The serial log prints the address in this form:

```text
Ethernet maintenance: http://10.0.0.25/
```

Use that address to open the same maintenance page over the wired network.

## Ethernet to CAN test bridge

The firmware also accepts classic CAN frames over UDP port `3333`. The UDP
payload is a packed `gs_host_frame` from `main/gs_usb.h`. Set `channel` to `0`
or `1`, set `can_id`, `can_dlc`, and the first eight bytes of `data`, then send
the packet to the board's Ethernet IP address. This path starts the selected
channel at 500 kbit/s on first use and is intended for VP230 testing.

The current bridge rejects frames with the CAN-FD flag because VP230 is a
classic CAN transceiver. CAN-FD Ethernet forwarding will be enabled after the
transceivers are replaced with CAN-FD parts.

## Project layout

| Path | Purpose |
| --- | --- |
| `main/gs_usb.c` | USB control requests and multi-channel frame parsing |
| `main/candlelight_twai.c` | Two TWAI-FD controller instances and USB replies |
| `main/ethernet.c` | YT8531 RGMII and DHCP setup |
| `main/web_server.c` | Wi-Fi station and HTTP maintenance page |
| `sdkconfig.defaults` | ESP-IDF project defaults |

## License

The firmware code follows the Apache-2.0 licensing used by the Espressif
source example on which the USB-CAN-FD implementation is based.

