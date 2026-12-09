# line-up-tool (avsync)

An SDI A/V sync measurement and line-up instrument for broadcast engineering, in the spirit of a Hitomi MatchBox or Valid8. It measures the audio/video timing of a flash-and-beep test signal on a capture card's SDI input, per embedded audio pair, and shows it in a web page. It can also generate a test signal on the card's output.

It runs headless on Ubuntu 24.04 as a systemd service (`avsyncd`) with a web interface on port 80. The hardware is a Blackmagic DeckLink SDI 4K. A DekTec backend is planned behind the same hardware abstraction layer.

![Web interface](docs/web-ui.png)

## Status

| Phase | What | State |
|---|---|---|
| 1 | Hardware validation: `check_system.sh`, `probe`, `duplex-test` | done |
| 2 | FlashBeep generator: `generate` | done |
| 3 | Measurement engine: `measure`, `selftest` (loopback milestone ±1 ms) | done; the baseline is repeatable across reboots ([docs/loopback-baseline.md](docs/loopback-baseline.md)) |
| 4 | Calibration and patterns | **partly done:** loopback calibration, YAML config, and Sync-it clip analysis and detection ([docs/patterns/syncit.md](docs/patterns/syncit.md)). **Still to do:** source zeroing / profiles, and validation with the HyperDeck. |
| 5 | Service and web interface | **first version:** `avsyncd`, the web page and the systemd unit. **Still to do:** authentication and a measurement log. |
| 6 | Other formats and patterns, DekTec backend | not started |

The format is 1080i 50 only, for now.

## Requirements

- Ubuntu 24.04 LTS, x86-64
- Blackmagic Desktop Video (tested with 16.6) and the matching DeckLink SDK, both from blackmagicdesign.com. The SDK is not redistributable and is not in this repository.
- Packages:
  ```bash
  sudo apt install build-essential cmake git dkms nlohmann-json3-dev catch2 \
      libyaml-cpp-dev libcpp-httplib-dev libturbojpeg0-dev ffmpeg
  ```
  `ffmpeg` is needed only to prepare test clips for the generator.

## Build

```bash
cmake -S . -B build -DDECKLINK_SDK_DIR=/path/to/"Blackmagic DeckLink SDK 16.6"/Linux
cmake --build build -j
./build/avsync_tests        # unit tests; need no hardware
```

Without `DECKLINK_SDK_DIR` only the engine and the tests are built. `avsyncd` is built when the DeckLink SDK, cpp-httplib, yaml-cpp and libturbojpeg are all found.

On the Ubuntu Server the checkout is `~/avsync`, the SDK is at `~/blackmagic/decklink-sdk`, and the build is in `~/avsync/build`.

## The service and web interface

```bash
sudo systemctl link /home/broadcasting/avsync/deploy/avsyncd.service   # once
sudo systemctl enable --now avsyncd
journalctl -u avsyncd -f                                               # log
sudo systemctl restart avsyncd                                         # after a rebuild
```

Then browse to `http://<server>/`. On a desktop-sized window the page does not scroll, apart from the right-hand column (preview, generator, calibration, help, diagnostics). The page shows:

- **Status line:** NO SIGNAL / WRONG FORMAT / NO TEST PATTERN / NO AUDIO / ACQUIRING / MEASURING, with what to do about it.
- **Header:** input format, pattern, flash period, calibration, and **Reference**: the card's Ref (genlock) input. "locked" means the generator output is timed to house reference; "free run" means it runs on the card's own clock, so a frame synchroniser fed from it will drop or repeat a frame now and then.
- **One bar per audio pair** (pair 1 = channels 1/2 … pair 8 = channels 15/16):
  - Positive = audio late. The colours follow **EBU R37-2007**:
    - green: within the per-stage limits, 5 ms early to 15 ms late;
    - amber: within the end-to-end limits for an output feeding transmission, 40 ms early to 60 ms late;
    - red: outside both.
  - A SPLIT pair is coloured by its worse channel. The limits can be changed in the config (`stage_limits_ms`, `end_to_end_limits_ms`).
  - The bar runs from twice the early end-to-end limit to twice the late one (−80 to +120 ms), so zero is left of centre. Off-scale values show an arrow.
  - **NO AUDIO** (greyed): the pair is silent, e.g. not carried by an embedder. It is never waited for.
  - **NO TONE:** audio is present, but there is no test burst on it.
  - **SPLIT:** the two channels of the pair differ by more than 1 ms. Both values are shown.
- **Picture preview:** 960×540, about 12 frames a second, for monitoring only. It is copied outside the measurement path and cannot affect it.
- **Generator:** plays FlashBeep or the Sync-it clip on the card's output, with an offset.
- **Loopback calibration:** with a short cable from the output to the input, *Calibrate* measures the card's own delay (about +0.56 ms) and subtracts it from every reading from then on. The service refuses to calibrate if the input is not the card's own output: it checks for the FlashBeep frame code.
- **Diagnostics:** counters, and a *Restart measurement* button.

Settings are in `~/.config/avsync/config.yaml`; [deploy/config.example.yaml](deploy/config.example.yaml) explains each key. The HTTP API is `GET /api/status`, `GET /api/preview.jpg`, `POST /api/generator {mode, offsetMs, pairs}`, `POST /api/calibrate`, `POST /api/calibration/clear` and `POST /api/reset`. There is no authentication yet, so keep the server on a trusted network.

**Only one program can use the card's input at a time.** Stop the service (`sudo systemctl stop avsyncd`) before using `avsync_cli measure`, `selftest`, `duplex-test` or `loopback-study`, and start it again afterwards.

## Command-line tool

```bash
./scripts/check_system.sh        # read-only report: card, driver, firmware, Secure Boot, build tools
./build/avsync_cli probe         # device capabilities, live input/reference status, readiness checks
./build/avsync_cli probe --json  # the same, as JSON
./build/avsync_cli --help        # every command and option
```

With a short SDI cable from the card's output to its input:

```bash
./build/avsync_cli duplex-test --seconds 60   # play and capture 1080i50 at the same time
./build/avsync_cli selftest                   # loopback milestone, about 5 minutes
```

- **`duplex-test`** plays 1080i50 with a machine-readable frame counter and a 1 kHz tone on all 16 embedded channels (channel n at −(17+n) dBFS) while capturing the same signal. It checks:
  - that every frame arrives in order;
  - that output timing has no late or dropped frames;
  - that audio packets are continuous at 1920 samples;
  - that audio packet times are locked to video stream times;
  - that every channel arrives on the right channel at the right level.
- **`selftest`** plays FlashBeep at offsets of 0, ±10, ±20, ±40 and ±100 ms on all 16 channels, and collects 10 readings at each. It checks that every reading equals the 0 ms baseline plus the offset to within ±1 ms, with a standard deviation under 1 ms.

To generate:

```bash
./build/avsync_cli generate                                   # FlashBeep until Ctrl+C
./build/avsync_cli generate --offset-ms 20 --channels 1-16 --seconds 60
scripts/prepare_clip.sh CLIP.mov ~/clips/name                 # decode a 1080i50 clip once
./build/avsync_cli generate --clip ~/clips/name --pairs 1,2,4 # loop it; audio on pairs 1, 2 and 4
```

**FlashBeep** is black with one 100% white frame every 2 s (`--period`):
- On the chosen channels (`--channels`, default 1,2) there is a 1 kHz burst exactly one frame (1920 samples) long, at −18 dBFS (`--level`), with 1 ms raised-cosine edges.
- The burst starts on the first sample of the flash frame, shifted by `--offset-ms` and rounded to whole samples (20.8 µs). Positive offsets make the audio late. The offset must stay within half a period minus the burst length (±960 ms at 2 s).
- Each field carries a machine-readable counter strip at the top of the picture. Burnt-in text at the bottom shows the settings and a frame timecode.

To measure without the service:

```bash
./build/avsync_cli measure                        # channels 1,2, until Ctrl+C
./build/avsync_cli measure --channels 1-16 --verbose --seconds 60
```

`measure` reports a state per channel (ACQUIRING, LOCKED, UNSTABLE or NO TONE) and the median of the last 5 readings, in ms and frames. Positive means audio late. Readings from the command line are raw: no calibration is applied.

`loopback-study --steps "C P M p P M c C M"` is a diagnostic. It starts and stops capture (C/c) and playback (P/p) in the order given, and measures (M) after each step, with timing data.

Exit status for all commands: 0 pass or ready, 1 no device or driver, 2 a check failed, 64 usage error.

## How the measurement works

- **Timebase:** everything is on the 48 kHz sample index taken from the card's video stream time. Software arrival times are never used.
  - The audio delivered with each frame is placed at that frame's start, not at the driver's audio packet time. DeckLink sometimes offsets the packet time at random on the first capture after the driver helper starts; when that happens, the capture restarts its input streams automatically ([docs/loopback-baseline.md](docs/loopback-baseline.md)).
  - A break in either stream resets detection, so no reading spans a discontinuity.
- **Flash:** each field is classed as white, dark or partial over the central half of the picture. A valid flash is exactly two white fields (field 1 + 2, or field 2 + the next field 1) between dark fields. Blended, frozen or one-field flashes give no reading and are counted as warnings.
- **Tone:** each channel is mixed with a quadrature oscillator at the pattern's tone frequency. It is then low-pass filtered with a 193-tap linear-phase FIR (delay compensated) and decimated to 12 kHz.
  - A burst counts only if it is at least 20 dB above the noise and above −50 dBFS, within 3% of the expected frequency and ±25% of the expected length, and enough of its power is in band.
  - Its time is the midpoint of the interpolated 50% crossings, minus half the burst length. This is unaffected by gain, edge shape and filter rise time.
- **Patterns:** a detector for each known pattern runs on every channel, so the pattern is recognised automatically ([engine/patterns/Patterns.h](engine/patterns/Patterns.h)):
  - FlashBeep: 1 kHz, 40 ms;
  - Sync-it: 2720 Hz + 5440 Hz, 15 ms.
- **Pairing:** each flash is paired with the bursts within ±half the flash period (at most ±1 s). One burst gives a reading, none gives NO TONE, and more than one gives AMBIGUOUS. Offsets beyond ±half the period alias to the nearer flash.
- **Lock:** a channel is LOCKED when 3 consecutive readings agree within 1 ms. Values blank after 2.5 periods without a reading.
- **Audio presence:** a channel is silent if its peak stays below −90 dBFS over 1.5 flash periods (3–15 s).
- **Calibration:** reading shown = raw + loopback correction. The correction is −(mean raw loopback reading), measured with the service's *Calibrate* button and stored with the date, the number of readings, the sd and the driver version. It is a repeatable instrument baseline, not an absolute calibration: a loopback measures the card's output and input together.

## Tests

```bash
./build/avsync_tests    # unit tests (Catch2); need no hardware
```

The tests run the engine against `hal/sim/SimCapture` and synthesised Sync-it signals, with exactly known impairments:
- fractional-sample offsets and flashes starting on field 2;
- noise, gain and polarity inversion;
- blended and frozen flashes, dropped frames and loss of input;
- silent and wrong-frequency channels, two bursts per flash, and offsets beyond half a period.

There are also tests of the operator readout: stripped pairs, wrong format and no signal. A round-trip test passes the real generator's output through the field analyser.

For tests on the hardware, see [docs/test-plan.md](docs/test-plan.md).

## Layout

```
engine/               signal generation and analysis; no vendor SDK
  Timebase.h          48 kHz sample-index timebase, 1080i50 constants
  FieldAnalyser.*     per-field luma statistics (runs in the capture callback)
  FlashDetector.*     field-accurate flash detection
  ToneDetector.*      I/Q tone-burst detection and timing (any whole-Hz tone)
  SyncMatcher.*       flash/burst pairing
  ReadingFilter.*     lock, stale guard, statistics, drift
  Measurement.*       the pipeline
  Readout.*           per-pair operator readout and guidance (what the web page shows)
  FrameCode.*         per-field machine-readable counter strip
  TextOverlay.*       burnt-in text
  patterns/           FlashBeep generator, ClipSource (loops a decoded clip), Patterns.h
hal/                  hardware abstraction; the engine never sees vendor types
  CapturedFrame.h     what a capture backend delivers per frame
  ICaptureDevice.h    capture interface
  IPlaybackDevice.h   scheduled playback interface
  DeviceInfo.h        backend-neutral device description
  decklink/           DeckLink backend: probe, capture, playback, duplex test
  sim/                simulated capture for tests
app/avsync_cli.cpp    command-line tool
app/avsyncd.cpp       the service; app/daemon/ holds its config and HTTP/API code
web/                  the web interface (static HTML/CSS/JS, no external assets)
deploy/               systemd unit and example config
docs/                 investigations, pattern analyses, test plan
tests/                unit tests
scripts/              system check, clip preparation and analysis
```
