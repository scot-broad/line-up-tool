# line-up-tool (avsync)

An SDI A/V sync measurement and line-up instrument for broadcast engineering, in the spirit of a Hitomi MatchBox or Valid8. It generates a flash-and-beep test signal on a capture card, measures audio/video timing on the card's input, and supports calibration to a known reference.

It runs headless on Ubuntu 24.04 as a systemd service with a web interface. The primary hardware is a Blackmagic DeckLink SDI 4K; a DekTec backend is planned behind the same hardware abstraction layer.

**Status: Phase 1 (hardware validation).** `avsync_cli probe` and `scripts/check_system.sh` work. Generation, measurement and the web interface are not written yet.

## Requirements

- Ubuntu 24.04 LTS, x86-64
- Blackmagic Desktop Video (tested with 16.6) and the matching DeckLink SDK, both from blackmagicdesign.com. The SDK is not redistributable and is not in this repository.
- Packages: `build-essential cmake git dkms libyaml-cpp-dev libcpp-httplib-dev nlohmann-json3-dev catch2`

## Build

```bash
cmake -S . -B build -DDECKLINK_SDK_DIR=/path/to/"Blackmagic DeckLink SDK 16.6"/Linux
cmake --build build -j
```

Without `DECKLINK_SDK_DIR` the project still builds, but with no hardware backend.

## Use

```bash
./scripts/check_system.sh        # read-only report: card, driver, firmware, Secure Boot, build tools
./build/avsync_cli probe         # device capabilities, live input/reference status, readiness checks
./build/avsync_cli probe --json  # the same, as JSON
```

`probe` exits 0 when a device can run the loopback milestone (1080i50 SDI capture and playback, full duplex), 1 when no device or driver is found, and 2 when a device fails a readiness check.

## Layout

```
hal/                  hardware abstraction; the engine never sees vendor types
  DeviceInfo.h        backend-neutral device description
  decklink/           DeckLink backend
app/avsync_cli.cpp    command-line tool
scripts/              system checks
```
