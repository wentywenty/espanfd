# Release Process

The firmware version is defined in main/version.h. Use semantic version tags such as v0.4.1.

Every pull request and push to main runs the host uCAN test and builds both USB images with ESP-IDF 6.3 for esp32s31.

Release command:

    git tag -a v0.4.1 -m "espanfd v0.4.1"
    git push origin main v0.4.1

The tag workflow publishes both binaries and SHA256SUMS as a GitHub Release. Release assets are not flashed automatically.

Each board reports S31- followed by its Wi-Fi base MAC in uppercase hexadecimal. The value is read from eFuse at boot and is stable across firmware updates. It is exposed as the USB iSerial descriptor in both USB modes.

