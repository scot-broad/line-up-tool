# Loopback baseline investigation (8 December 2026)

## Symptom

The raw loopback reading at 0 ms offset (output → short SDI cable → input on the same DeckLink SDI 4K) was +0.562 ms on two self-tests. After a reboot it was −5.500 ms on all 16 channels and at every offset. Relative offsets passed in both cases, but the absolute value matters for calibration.

## Method

`avsync_cli loopback-study` runs a script of steps: start/stop capture (`C`/`c`), start/stop playback (`P`/`p`), wait (`W<ms>`), set the offset for the next playback (`O<ms>`) and measure (`M`). Each `M` prints the reading minus the applied offset and two diagnostics:

- **packet-video**: the driver's audio packet time (`IDeckLinkAudioInputPacket::GetPacketTime`) minus the video stream time of the frame it arrived with, in samples. This should be 0.
- **video loop**: the input frame's hardware reference timestamp minus the output's hardware completion timestamp for the same frame (identified by the frame-code strip). This is the video path alone.

## Findings

1. **The shift is on the input side, in the driver's audio timestamps.** In a bad session the audio packet time is offset from the video stream time by a constant for the whole capture session. The reading error equals that offset exactly:

   | packet − video (samples) | reading (ms) | error (ms) |
   |---|---|---|
   | 0 | +0.562 | — |
   | −291 | −5.500 | −6.06 = −291 / 48 |
   | −1251 | −25.500 | −26.06 |
   | −1731 | −35.500 | −36.06 |
   | +189 | +4.500 | +3.94 |

   The video loop delay did not change (about 0.1 ms in every session). The audio *content* that comes with each frame is still that frame's audio. Only the label (packet time) is wrong.

2. **What triggers it:** the first capture session after the Desktop Video helper starts (at boot, or `systemctl restart DesktopVideoHelper`) gets a bad offset about half the time. Seen values: +189, −290, −291, −771, −1181, −1251, −1731, +1249 samples. Waiting 30 s after the restart before capturing does not help. Starting capture without an input signal does not trigger it. Restarting playback keeps the bad offset; stopping and restarting capture clears it. Later capture sessions were always 0, in about 40 sessions.

3. **In the bad state the audio itself can also slip.** With the timestamps corrected (fix 1 below), two of about 25 playback restarts inside a bad capture session read about 19 ms early (−908 and −916 samples) for that playback session only. The packet offset did not change. It happened in a self-test and in a scripted repeat, both at the third playback start (−10 ms). It was never seen in about 60 playback restarts inside good capture sessions. So the bad state cannot simply be corrected; it has to be avoided.

4. **The baseline varies by about 1 sample between helper starts:** +0.562 or +0.583 ms (sometimes +0.541). This is ±0.02 ms, which does not matter at the ±1 ms target.

## Fix

1. **Audio time from video time.** `DeckLinkCapture` no longer uses the packet time as the audio timeline. The audio of each callback is placed at the video stream time of the frame it arrived with. The packet time is kept in `CapturedFrame::audioPacketTime` for diagnostics.
2. **Automatic input resync.** If the packet time and the video stream time disagree on 3 consecutive frames (with an input signal present), `next()` stops, disables, re-enables and restarts the input streams. It does this at most 8 times per `start()`, and marks the next frame as dropped so that the engine resets. `measure` and `selftest` print a note when this happens. One restart has always been enough.

`duplex-test` still reports a non-zero packet offset (it reads the driver directly), so the driver quirk stays visible.

## Verification

- Fix 1 alone: 8 helper restarts with 3 bad sessions (−771, −771, −290 samples), all reading +0.541 to +0.562 ms. 3 reboots with 2 bad first sessions (−1181, +1249), all reading +0.562 to +0.583 ms. A later selftest-style run still showed the slip described in finding 3, which led to fix 2.
- Fixes 1 and 2: 6 helper restarts with 4 resyncs; every reading was +0.541 to +0.562 ms with packet − video = 0 afterwards. 4 full 16-channel self-tests, each the first session after a helper restart: all PASS, baseline +0.562 to +0.583 ms.
- Fixes 1 and 2, 3 reboots with a full 16-channel self-test as the first DeckLink use: every boot came up in the bad state, and each needed and got 1 resync. All PASS, baseline +0.562 ms on all 16 channels each time.

## Remaining notes

- The driver fault was seen with Desktop Video 16.6 on kernel 7.0.0-44. It may be worth reporting to Blackmagic with the `loopback-study` output.
- Calibration now stores the loopback baseline (the web interface's *Calibrate* button; +0.562 ms on this card and cable on 8 December). Expect ±0.02 ms (one sample) between driver restarts.
- The loopback measures output and input together. Splitting the embed and de-embed contributions needs an external reference (for example a known-good generator), which is planned with calibration.

