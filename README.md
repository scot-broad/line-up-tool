# line-up-tool (avsync)

An SDI A/V sync measurement and line-up instrument for broadcast engineering, in the spirit of a Hitomi MatchBox or Valid8. It generates a flash-and-beep test signal on a capture card, measures audio/video timing on the card's input, and supports calibration to a known reference.

It runs headless on Ubuntu 24.04 as a systemd service with a web interface. The primary hardware is a Blackmagic DeckLink SDI 4K; a DekTec backend is planned behind the same hardware abstraction layer.

**Status: Phase 1 (hardware validation).** `scripts/check_system.sh`, `avsync_cli probe` and `avsync_cli duplex-test` work, and the duplex loopback test passes on a DeckLink SDI 4K. Test-signal generation, measurement and the web interface are not written yet.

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

With a short SDI cable from the card's output to its input:

```bash
./build/avsync_cli duplex-test --seconds 60   # play and capture 1080i50 at the same time
```

`duplex-test` plays 1080i50 with a machine-readable frame counter and a 1 kHz tone on all 16 embedded channels (channel n at −(17+n) dBFS) while capturing the same signal. It checks that every frame arrives in order, that output timing has no late or dropped frames, that audio packets are continuous at 1920 samples, that audio packet times are locked to video stream times, and that every channel arrives on the right channel at the right level.

Exit status for all commands: 0 pass or ready, 1 no device or driver, 2 a check failed, 64 usage error.

## Layout

```
hal/                  hardware abstraction; the engine never sees vendor types
  DeviceInfo.h        backend-neutral device description
  decklink/           DeckLink backend
app/avsync_cli.cpp    command-line tool
scripts/              system checks
```
