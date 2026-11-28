# Experimental PCAN USB mode

The PCAN build exposes interface 0 with the two-channel uCAN endpoint
layout. It handles firmware-info and driver-load requests, nominal and
data bit timing, reset, normal and listen-only modes, CAN data transfers,
bus status, and clock calibration messages.

Build for ESP32-S31 from the repository root after exporting ESP-IDF.
The separate build directory and sdkconfig keep the default gs_usb + CDC
build available.

```powershell
idf.py -B build-pcan -D SDKCONFIG=build-pcan/sdkconfig -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;experimental/pcan/sdkconfig.defaults' -D IDF_TARGET=esp32s31 build
```

The default test identity is `cafe:4031`. Connect the USB OTG data port
to the host. The USB Serial/JTAG port is used for flashing and logging.
The firmware advertises WinUSB through a Microsoft OS 2.0 descriptor.
Use a userspace client or add a matching ID to a lab host driver.

The ESP32-S31 bench test on Linux verified high-speed enumeration,
firmware-info and WinUSB descriptor reads, driver-load control, 500 kbit/s
nominal and 2 Mbit/s data timing in listen-only mode on both channels,
RX barrier replies, and clock calibration. Windows WinUSB binding,
PCAN-View, the stock Linux driver, and external CAN traffic remain
unverified. Per-frame
single-shot and self-reception, programmable filters, and non-ISO FD
switching are currently unsupported. Ethernet bridge configuration is
independent of the USB build selection.

## Firmware updates

On Linux, `dfu-util` 0.11 was used to update the experimental USB build and
switch back to the default build. Use the ESP32-S31 application binary.

```bash
dfu-util -d cafe:4031 -l
dfu-util -d cafe:4031 -a 0 -D build-pcan/usb_twai_adapter.bin
```

See the [firmware update guide](../../README.md#firmware-updates) for initial
flashing, Ethernet and Wi-Fi OTA, and first-boot confirmation.

## Codec test

Run the standalone uCAN codec test from the repository root.

```sh
gcc -std=c11 -Wall -Wextra -Werror -I main experimental/pcan/ucan.c experimental/pcan/test_ucan.c -o test_ucan
./test_ucan
```

The wire format is documented by the Linux
[uCAN definitions](https://github.com/torvalds/linux/blob/master/include/linux/can/dev/peak_canfd.h)
and [PEAK USB FD driver](https://github.com/torvalds/linux/blob/master/drivers/net/can/usb/peak_usb/pcan_usb_fd.c).
