# line-up-tool (avsync)

An SDI A/V sync measurement and line-up instrument for broadcast engineering, in the spirit of a Hitomi MatchBox or Valid8. It generates a flash-and-beep test signal on a capture card, measures audio/video timing on the card's input, and supports calibration to a known reference.

It runs headless on Ubuntu 24.04 as a systemd service with a web interface. The primary hardware is a Blackmagic DeckLink SDI 4K; a DekTec backend is planned behind the same hardware abstraction layer.

**Status: Phase 3 (measurement engine).** The loopback baseline is repeatable across reboots (+0.56 ms; see docs/loopback-baseline.md). Phases 1 and 2 are complete: hardware validation (`check_system.sh`, `probe`, `duplex-test`) and the FlashBeep generator (`generate`). `avsync_cli measure` and `avsync_cli selftest` measure A/V offset on the SDI input. Readings are raw (burst onset − flash time); calibration (Phase 4) and the web interface (Phase 5) are not written yet.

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

To play the FlashBeep test pattern:

```bash
./build/avsync_cli generate                      # until Ctrl+C
./build/avsync_cli generate --offset-ms 20 --channels 1-16 --seconds 60
```

FlashBeep is black with one 100% white frame every 2 s (`--period`). On the chosen channels (`--channels`, default 1,2) there is a 1 kHz burst exactly one frame (1920 samples) long, at −18 dBFS (`--level`), with 1 ms raised-cosine edges. The burst starts on the first sample of the flash frame, shifted by `--offset-ms` and rounded to whole samples (20.8 µs). Positive offsets make the audio late. The offset must stay within half a period minus the burst length (±960 ms at 2 s). Each field carries a machine-readable counter strip at the top of the picture, and burnt-in text at the bottom shows the settings and a frame timecode.

To measure:

```bash
./build/avsync_cli measure                        # channels 1,2, until Ctrl+C
./build/avsync_cli measure --channels 1-16 --verbose --seconds 60
./build/avsync_cli selftest                       # loopback milestone, about 5 minutes
```

`measure` reports, per channel, a state (ACQUIRING, LOCKED, UNSTABLE or NO TONE) and the median of the last 5 readings in ms and frames. Positive means audio late. Overall states are NO SIGNAL, WRONG FORMAT, NO TEST PATTERN and MEASURING.

`loopback-study --steps "C P M p P M c C M"` is a diagnostic. It starts and stops capture and playback in the order given, and prints the reading and timing data after each M.

`selftest` needs the loopback cable. It plays FlashBeep at offsets of 0, ±10, ±20, ±40 and ±100 ms on all 16 channels, waits for lock and collects 10 readings at each. It then checks that every reading equals the 0 ms baseline plus the offset to within ±1 ms, with a standard deviation under 1 ms.

### How the measurement works

- **Timebase:** everything is on the 48 kHz sample index taken from the card's video stream time. The audio delivered with each frame is placed at that frame's start, not at the driver's audio packet time: DeckLink sometimes offsets the packet time at random on the first capture after the driver helper starts. When that happens, the capture restarts its input streams automatically. See [docs/loopback-baseline.md](docs/loopback-baseline.md). Software arrival times are never used. A break in either stream resets detection, so no reading spans a discontinuity.
- **Flash:** each field is classed as white, dark or partial over the central half of the picture. A valid flash is exactly two white fields (field 1 + 2, or field 2 + the next field 1) between dark fields. Blended, frozen or one-field flashes give no reading and are counted as warnings.
- **Tone:** each channel is mixed with a 1 kHz quadrature oscillator. It is low-pass filtered with a 193-tap linear-phase FIR whose delay is compensated, and decimated to 12 kHz. A burst counts only if it is at least 20 dB above the noise and above −50 dBFS, within 3% of 1 kHz, 40 ms ±25% long, and at least 80% in band. Its time is the midpoint of the interpolated 50% crossings, minus 959.5 samples. This is unaffected by gain, edge shape and filter rise time.
- **Pairing:** each flash is paired with the bursts within ±half the flash period (at most ±1 s). One burst gives a reading, none gives NO TONE, and more than one gives AMBIGUOUS. Offsets beyond ±half the period alias to the nearer flash.
- **Lock:** a channel is LOCKED when 3 consecutive readings agree within 1 ms. Values blank after 2.5 periods without a reading.

Exit status for all commands: 0 pass or ready, 1 no device or driver, 2 a check failed, 64 usage error.

## Tests

```bash
./build/avsync_tests    # unit tests (Catch2); need no hardware
```

The tests run the engine against `hal/sim/SimCapture`, which simulates the signal with exactly known impairments. These include fractional-sample offsets, flashes starting on field 2, noise, gain, polarity inversion, blended and frozen flashes, dropped frames, loss of input, silent and wrong-frequency channels, two bursts per flash and offsets beyond half a period. A round-trip test also passes the real generator's output through the field analyser.

## Layout

```
engine/               signal generation and analysis; no vendor SDK
  Timebase.h          48 kHz sample-index timebase, 1080i50 constants
  FieldAnalyser.*     per-field luma statistics (runs in the capture callback)
  FlashDetector.*     field-accurate flash detection
  ToneDetector.*      I/Q tone-burst detection and timing
  SyncMatcher.*       flash/burst pairing
  ReadingFilter.*     lock, stale guard, statistics, drift
  Measurement.*       the pipeline
  FrameCode.*         per-field machine-readable counter strip
  TextOverlay.*       burnt-in text
  patterns/FlashBeep.*
hal/                  hardware abstraction; the engine never sees vendor types
  CapturedFrame.h     what a capture backend delivers per frame
  ICaptureDevice.h    capture interface
  IPlaybackDevice.h   scheduled playback interface
  DeviceInfo.h        backend-neutral device description
  decklink/           DeckLink backend: probe, capture, playback, duplex test
  sim/                simulated capture for tests
app/avsync_cli.cpp    command-line tool
tests/                unit tests
scripts/              system checks
```
