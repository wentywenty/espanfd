<h1 align="center">espanfd</h1>
<p align="center"><strong>Dual-channel CAN-FD gateway for ESP32-S31</strong></p>
<p align="center">Linux SocketCAN over USB · CAN tunnels over Gigabit Ethernet · Web diagnostics</p>
<p align="center">
  <a href="#build-and-flash">Quick start</a> ·
  <a href="#hardware">Wiring</a> ·
  <a href="#usb-can-fd">SocketCAN</a> ·
  <a href="#cannelloni-over-ethernet">Ethernet</a> ·
  <a href="#validation">Bench results</a>
</p>

**ESP32-S31-Function-CoreBoard-1** · **ESP-IDF 6.3** · **2 independent TWAI-FD channels**

## Data paths

```mermaid
flowchart LR
    USB["USB OTG<br/>gs_usb + CDC or experimental uCAN"] <--> S31["ESP32-S31"]
    ETH["Gigabit Ethernet<br/>Cannelloni / PCAN-Gateway UDP"] <--> S31
    WEB["Browser<br/>Ethernet or Wi-Fi STA"] --> S31
    S31 <--> CAN0["CAN0<br/>External transceiver"]
    S31 <--> CAN1["CAN1<br/>External transceiver"]
    classDef gateway fill:#155e75,color:#fff,stroke:#22d3ee,stroke-width:2px
    class S31 gateway
```

| Interface | Host-side entry point |
| --- | --- |
| USB, default | `1D50:606F` · Linux `gs_usb` and CDC-ACM |
| USB, experimental | `CAFE:4031` · dual-channel uCAN with a WinUSB descriptor |
| Ethernet | UDP v2 Cannelloni on `20000–20001` and PCAN-Gateway UDP on `21000–21001` |
| Maintenance | Dashboard at `/`, JSON at `/api/status`, and `status` over CDC |

## Validation

| Capability | Bench result |
| --- | --- |
| Default USB | Jetson enumerated `can0`, `can1`, and CDC-ACM on one USB data connection |
| Network and dashboard | Ethernet DHCP and HTTP access verified. Wi-Fi station association and DHCP verified |
| Cannelloni UDP v2 | Upstream Cannelloni 2.1.3 transferred 200 64-byte CAN-FD frames in each direction over Ethernet and the wired CAN bench, with all payloads matching |
| PCAN USB | Linux verified high-speed enumeration, firmware info, driver-load control, 500 kbit/s / 2 Mbit/s listen-only setup on both channels, RX barriers, and clock calibration. Five consecutive runs completed without re-enumeration |
| PCAN-Gateway UDP | A protocol test client transferred 100 classic CAN and 100 CAN-FD/BRS frames in each direction. PEAK Virtual PCAN-Gateway interoperability remains open |
| Physical CAN-FD | The two bench channels exchanged 30,000 64-byte FD frames at 500 kbit/s / 2 Mbit/s with no loss or duplicates. Qualification with confirmed CAN-FD-rated transceivers and independent buses remains open |
| Firmware updates | USB DFU verified in both USB builds. Ethernet and Wi-Fi OTA verified slot switching, and first-boot rollback was tested on hardware |

The USB and network paths have enough bench coverage to wrap up the prototype. Windows driver binding, PCAN-View, and independent CAN-FD bus load tests remain open. [Project status](docs/PROJECT_STATUS.md) · [PCAN test notes](experimental/pcan/README.md)

### Release status

The ESP32-S31 prototype is ready for controlled bench use. The default
firmware, experimental PCAN USB firmware, USB DFU, Ethernet OTA, Wi-Fi OTA,
Cannelloni, PCAN-Gateway UDP, dual-channel CAN-FD traffic, mixed classic/FD
operation, and malformed-packet handling have been exercised. Production
release still requires a Windows PCAN-View check, an official PEAK client
check, and independent CAN-FD bus hardware.

## Hardware

| Channel | ESP TX → transceiver TXD | ESP RX ← transceiver RXD |
| --- | --- | --- |
| CAN0 | GPIO4 · J2 pin 32 | GPIO43 · J2 pin 17 |
| CAN1 | GPIO44 · J2 pin 18 | GPIO45 · J2 pin 15 |

Use one transceiver per channel, share logic ground, and connect CANH and CANL on the transceiver side. Terminate each end of the bus with 120 Ω. Use CAN-FD-rated transceivers for FD traffic. GPIO5 and GPIO6 are reserved for the onboard YT8531 Ethernet PHY.

Use **USB Serial/JTAG** for flashing and logs, **USB OTG** for CAN data and CDC maintenance, and **RJ45** for the UDP bridge. [Espressif board guide](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s31/esp32-s31-function-coreboard-1/user_guide.html)

## Build and flash

Install ESP-IDF 6.3 with `esp32s31` target support. For an ESP-IDF checkout on Windows, run `install.bat esp32s31` from the SDK directory once. Run the following in PowerShell after pointing `export.ps1` to that checkout.

```powershell
. D:\env\esp-idf\export.ps1
git clone https://github.com/wentywenty/espanfd.git
cd espanfd
idf.py set-target esp32s31
idf.py build
idf.py -p COM110 flash monitor
```

Replace `COM110` with your board's USB Serial/JTAG port. The application image is at `build/usb_twai_adapter.bin`. Use a full `idf.py flash` when migrating to the 16 MiB partition layout, which contains a 3 MiB factory partition and two 3 MiB OTA slots.

## USB-CAN-FD

After connecting USB OTG to Linux, use `lsusb -d 1d50:606f` and `ip -brief link` to find the device and SocketCAN interfaces. With `can-utils` installed, start with classic CAN.

```bash
sudo ip link set can0 up type can bitrate 500000
candump can0
```

For CAN-FD, match the bus and transceiver to the 500 kbit/s arbitration and 2 Mbit/s data rates below. Use the same procedure for `can1`.

```bash
sudo ip link set can0 down
sudo ip link set can0 up type can bitrate 500000 dbitrate 2000000 fd on
cansend can0 123##1DEADBEEF
```

Open the CDC-ACM port under `/dev/ttyACM*` and send `status` followed by Enter to read both IPv4 addresses and channel states. Run `sudo ip link set can0 down` to stop the channel.

### Experimental PCAN USB

Select the uCAN USB variant at build time. The independent build directory keeps the default image available.

```powershell
idf.py -B build-pcan -D SDKCONFIG=build-pcan/sdkconfig -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;experimental/pcan/sdkconfig.defaults' -D IDF_TARGET=esp32s31 build
idf.py -B build-pcan -D SDKCONFIG=build-pcan/sdkconfig -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;experimental/pcan/sdkconfig.defaults' -p COM110 flash
```

The host client or lab driver needs a match for `CAFE:4031`. [PCAN USB setup and test coverage](experimental/pcan/README.md)

## Cannelloni over Ethernet

In `idf.py menuconfig`, open **espanfd Ethernet CAN**, set the host IPv4 address under **Peer IPv4 address**, and rebuild. Leave it empty to disable Cannelloni. The bridge checks the configured peer IP and source port on Ethernet.

```bash
sudo modprobe vcan
sudo ip link add vcan0 type vcan
sudo ip link add vcan1 type vcan
sudo ip link set vcan0 up
sudo ip link set vcan1 up
```

Set `BOARD_IP` to the board's Ethernet DHCP address. Run one client per channel in separate terminals. [Cannelloni upstream](https://github.com/mguentner/cannelloni)

```bash
cannelloni -I vcan0 -R "$BOARD_IP" -l 20000 -r 20000
cannelloni -I vcan1 -R "$BOARD_IP" -l 20001 -r 20001
```

For **PCAN-Gateway UDP**, set its separate peer IPv4 address and use ports `21000` for CAN0 and `21001` for CAN1. The implementation uses UDP data frames without a gateway handshake or CRC.

The first valid incoming datagram starts a network-owned channel at 500 kbit/s. For a receive-only Cannelloni session, send a v2 DATA datagram with zero frames from the configured peer and source port. USB can take ownership per channel. Stop that USB channel before starting it from Ethernet. Enable the Ethernet CAN-FD option only for a matching bus and CAN-FD-rated transceivers.

## Web maintenance page

The board joins the configured Wi-Fi network in station mode. Ethernet and Wi-Fi obtain separate DHCP addresses. Look for `Wi-Fi maintenance:` or `Ethernet maintenance:` in the serial log, then open the printed URL. The dashboard refreshes once per second.

```bash
curl "http://${BOARD_IP}/api/status"
```

## Firmware updates

First install an update-capable firmware and its partition table using USB
Serial/JTAG and `idf.py flash`. Use the application image
`usb_twai_adapter.bin` for subsequent updates. The device verifies the
image, stages it in the other OTA slot, and reboots. The new image confirms
its slot after USB and web initialization. The previous image remains
available to the bootloader if the new image resets before confirmation.

### USB OTG

Connect the USB OTG data port and use `dfu-util` 0.11 or newer. The
default USB build exposes DFU alongside gs_usb and CDC. Use `cafe:4031`
in place of `1d50:606f` for the experimental PCAN USB build.

```bash
dfu-util -d 1d50:606f -l
dfu-util -d 1d50:606f -a 0 -D build/usb_twai_adapter.bin
```

### Ethernet and Wi-Fi

In `idf.py menuconfig`, set **espanfd Firmware Update → Network OTA token**
to a private value of at least 16 characters, rebuild, and flash once.
An empty token disables network uploads. Use a trusted LAN because this
endpoint uses plain HTTP. The tool prompts for the token or reads
`ESPANFD_OTA_TOKEN` from its environment.

```bash
python tools/espanfd-update.py "$BOARD_IP" build/usb_twai_adapter.bin
```

Use either the RJ45 or Wi-Fi DHCP address for `BOARD_IP`. The tool waits
until the new slot reports that it has confirmed startup after reboot.
For an existing `sdkconfig`, enable **TinyUSB → Device Firmware Upgrade →
DFU** and **Bootloader config → Application confirmation → By application**
if the saved configuration predates the upgrade support.

## Project layout

| Path | Purpose |
| --- | --- |
| [main/gs_usb.c](main/gs_usb.c) | Default USB protocol and CDC maintenance |
| [main/pcan_usb.c](main/pcan_usb.c) | Experimental uCAN device, endpoints, and host requests |
| [main/candlelight_twai.c](main/candlelight_twai.c) | Two TWAI-FD controllers, frame queues, and channel ownership |
| [main/ethernet_bridge.c](main/ethernet_bridge.c) | Cannelloni and PCAN-Gateway UDP |
| [main/web_server.c](main/web_server.c) · [main/dashboard.html](main/dashboard.html) | Wi-Fi station, status API, and dashboard |
| [sdkconfig.defaults](sdkconfig.defaults) · [partitions.csv](partitions.csv) | Build defaults and 16 MiB flash layout |
| .github/workflows/ci.yml | Pull request and main-branch CI |
| .github/workflows/release.yml | Tag-triggered GitHub Release packaging |
| main/version.h and main/identity.c | Firmware version and eFuse-derived USB SN |
| RELEASE.md | Versioning, CI, release, and serial-number procedure |

## License

The firmware code follows the Apache-2.0 licensing used by the Espressif source example on which the USB-CAN-FD implementation is based.
