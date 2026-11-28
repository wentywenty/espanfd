#!/usr/bin/env python3
"""Upload an espanfd application binary over Ethernet or Wi-Fi."""

import argparse
import getpass
import http.client
import ipaddress
import json
import os
import sys
import time
from pathlib import Path


def status(address):
    conn = http.client.HTTPConnection(address, timeout=3)
    try:
        conn.request("GET", "/api/status")
        response = conn.getresponse()
        if response.status != 200:
            raise RuntimeError(f"Status request failed with HTTP {response.status}")
        result = json.loads(response.read())
        if result.get("product") != "espanfd" or not result.get("app_slot"):
            raise RuntimeError("Target is not running espanfd with OTA support")
        return result
    finally:
        conn.close()


def upload(address, image, token):
    conn = http.client.HTTPConnection(address, timeout=90)
    try:
        with image.open("rb") as firmware:
            length = os.fstat(firmware.fileno()).st_size
            if not 0 < length <= 3 * 1024 * 1024 or firmware.read(1) != b"\xe9":
                raise ValueError("Expected an ESP application image of at most 3 MiB")
            firmware.seek(0)
            conn.request("POST", "/api/ota", firmware, headers={
                "Authorization": f"Bearer {token}",
                "Content-Type": "application/octet-stream",
                "Content-Length": str(length),
            })
        response = conn.getresponse()
        body = response.read().decode("utf-8", "replace")
        if response.status != 200 or not json.loads(body).get("rebooting"):
            raise RuntimeError(f"Upload failed with HTTP {response.status}: {body}")
    finally:
        conn.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("address", type=ipaddress.IPv4Address, help="board Ethernet or Wi-Fi IPv4 address")
    parser.add_argument("image", type=Path, help="usb_twai_adapter.bin")
    args = parser.parse_args()
    address = str(args.address)
    try:
        before = status(address)
        if not before.get("ota_enabled"):
            raise RuntimeError("Set the network OTA token in the device firmware first")
        token = os.environ.get("ESPANFD_OTA_TOKEN") or getpass.getpass("OTA token: ")
        if len(token) < 16:
            raise ValueError("OTA token must be at least 16 characters")
        upload(address, args.image, token)
        print(f"Image accepted. Waiting for {address} to boot into its new slot.", flush=True)
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            time.sleep(1)
            try:
                after = status(address)
            except (OSError, http.client.HTTPException, RuntimeError, ValueError):
                continue
            if (after["app_slot"] in ("ota_0", "ota_1")
                    and after["app_slot"] != before["app_slot"]
                    and after.get("app_confirmed") is True):
                print(f"Confirmed slot: {after['app_slot']}")
                return 0
        raise RuntimeError("Image accepted, but the new slot could not be confirmed at this address")
    except (OSError, http.client.HTTPException, RuntimeError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
