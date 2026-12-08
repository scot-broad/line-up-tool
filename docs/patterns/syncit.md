# Sync-it test clip: analysis (8 December 2026)

Source: sync-it.co.uk/support, "Sync-it Plus test videos", the **1080i 50** download (`Sync-it 50fps 1080i Apple Pro Res PCM audio.mov.zip`, 213 MB). The site states no licence terms. The clip is not stored in this repository. Download it and decode it locally (see "Playing it from the generator").

The page gives no technical description of the signal. Everything below was measured from the file with `ffprobe`, `ffmpeg` and `scripts/analyse_clip.py`.

## Container

| | |
|---|---|
| Video | Apple ProRes 422 LT (`apcs`), 1920×1080, 10-bit 4:2:2, 25 frames/s, interlaced, **top field first** |
| Audio | PCM signed 16-bit little-endian, 48 kHz, 2 channels |
| Length | 60.000 s: 1500 frames, 2 880 000 samples per channel |
| Timecode | 01:00:00:00 (tmcd track) |

## Picture

- **Background:** a dark-grey picture of a phone-style dial with a moving dot, and a caption. Mean luma about 30 (8-bit), with a white fraction near 0.
- **Frame 0:** carries a "Sync-it" title overlay (one partial field, 86% white). It has no flash.
- **The flash:** one **full white frame, both fields**, at frames 25, 50, 75 … 1475. That is every 25 frames (1.000 s), 59 flashes in all. Luma is about 254 in 8-bit (10-bit code about 1020, i.e. super-white).
  - There are no partial or blended flash fields.
  - Every flash is preceded and followed by dark fields.

## Audio

- **A burst every 1.000 s**, starting at samples 0, 48 000, 96 000 …: 60 bursts, including one at t = 0 that has no flash. That one fades in over its first few milliseconds; the rest are identical.
- **Between bursts there is digital silence:** every sample is 0.
- **Each burst is exactly 720 samples (15.0 ms) long.** Sample 0 is 0, and samples 1–719 are non-zero. It starts abruptly, with no ramp, at zero phase, rising.
- **Content:** two sines of equal amplitude, at about **2720 Hz** (fundamental) and **5440 Hz** (2nd harmonic), each about −6 dBFS. The sum peaks at −1.1 dBFS, with an RMS of −6.0 dBFS. Higher harmonics are more than 40 dB down.
- **The bursts are sample-for-sample identical** from second 1 onward.
- **Channels 1 and 2 are the same signal.** They differ only by ±1 LSB (dither).

## A/V relationship

The burst starts on the **first sample of the flash frame**. The analysis script pairs each flash with its burst at +0.021 ms, which is the one-sample difference between the first sample and the first non-zero sample. So the clip as authored is in sync: a perfect chain reads 0.

## How avsync detects it

The picture marker is the same as FlashBeep's (two white fields between dark ones), so `FlashDetector` needs no change. The dark-grey background is learnt as the black level.

The audio uses the general `ToneDetector` with the `patterns::syncIt()` parameters (`engine/patterns/Patterns.h`):

| Parameter | FlashBeep | SyncIt |
|---|---|---|
| Tone (oscillator) | 1000 Hz | 2720 Hz |
| Nominal duration | 40 ms | 15 ms |
| Burst centre after onset | 959.5 samples | 359.5 samples |
| Minimum in-band power | 80% | 35% (half the power is the 2nd harmonic) |

Both detectors run on every channel. Each is blind to the other's tone (more than 600 Hz away), so the pattern is recognised automatically, and the reading and the UI say which one was found. The reading is onset − flash time, where onset = (midpoint of the 50% points) − 359.5. Because the burst has square edges, the 50% points sit half a sample outside the first and last non-zero samples. Its midpoint is therefore independent of gain and of the filter.

Polarity works as for FlashBeep, because the burst starts at zero phase, rising.

## Results

- **Simulation (`tests/test_measurement.cpp`, "SyncIt" cases):**
  - offsets 0, ±20, 3.3, −100 and 400 ms all read within 0.05 ms;
  - −20 dB gain with noise at −70 dBFS reads within 0.1 ms;
  - a silent channel reports NO TONE with a silent peak level.
- **Hardware loopback with the real clip content (8 December 2026):** the clip was played from the card's output with `generate --clip` and measured on its input. All 16 channels locked:
  - clip as authored: **+0.529 ms**, sd 0.000, 2719.8 Hz, polarity normal;
  - with a +20 ms offset: **+20.529 ms**.

  The FlashBeep loopback baseline on the same cable is +0.562 ms. The 0.03 ms difference (1.6 samples) is within the edge-shape difference between the two bursts.

## Playing it from the generator

```bash
scripts/prepare_clip.sh "Sync-it 50fps 1080i Apple Pro Res PCM audio.mov" ~/clips/syncit-1080i50/syncit-1080i50-f25-274
avsync_cli generate --clip ~/clips/syncit-1080i50/syncit-1080i50-f25-274 [--pairs 1,2,4] [--offset-ms X]
```

By default the script decodes frames 25–274 (10 s, starting on a flash), about 1 GB of raw video. The audio is copied to each pair given in `--pairs` (default all 8). Playing from the card is useful for testing, but it is not the real use, which is playing the clip from a HyperDeck or a playout server.

## Still to check (needs the real chain)

- Playback from the HyperDeck: is the reading stable across repeated plays and restarts? At the start of each play, the t = 0 burst has no flash, and the first flash is 1 s later, exactly one period away. It should give no reading, because pairing waits for the period to be confirmed. This needs checking on real playback.
- A loop point or clip restart puts a gap in the flash period, so the period has to be confirmed again. That takes about 3 s.
- Frame-rate or format conversion upstream (for example 59.94 Hz), and audio paths that low-pass below 5 kHz. The 2720 Hz fundamental alone is enough: the in-band threshold is 35% and a pure fundamental is 100%.
