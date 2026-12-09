# Hardware test plan

The tests below need a person at the rack. Each has a pass condition; record the result and any numbers in the last column of its table.

**State left on the Ubuntu Server on the evening of 8 December 2026**

- `avsyncd` is running and enabled at boot. The web interface is at **http://192.168.1.221/**.
- The loopback cable is connected (card SDI output → SDI input). The calibration was done with it: correction −0.562 ms.
- The generator is playing the **Sync-it clip at −12 ms on pairs 1, 2, 3 and 5**. The page should therefore show −12.0 ms on those pairs, and pairs 4, 6, 7 and 8 greyed out as NO AUDIO.
- The Sync-it 1080i50 clip is in `~/clips/syncit-1080i50/syncit-1080i50.mov`. The 10 s decoded loop used by the generator is next to it.

Useful commands on the server:

```bash
sudo systemctl status avsyncd        # is the service running
journalctl -u avsyncd -f             # its log
sudo systemctl stop avsyncd          # free the card for avsync_cli (start it again afterwards)
curl -s localhost/api/status | python3 -m json.tool | less
```

## 1. Web interface first look (5 min)

| # | Do | Pass if | Result |
|---|---|---|---|
| 1.1 | Open http://192.168.1.221/ from your desk PC, and from a tablet or phone if you have one. | The page loads. The banner says MEASURING, pattern Sync-it, period 1.00 s, calibration −0.56 ms. | |
| 1.2 | Look at the pair rows. | Pairs 1, 2, 3 and 5 read **−12.0 ms, audio early**, as amber bars left of zero (beyond R37's 5 ms early per-stage limit). Pairs 4, 6, 7 and 8 are grey, NO AUDIO. | |
| 1.3 | Generator: set the offset to 10, then 30, 80 and 150. | After about 4 s at each: +10.0 green; +30.0 amber; +80.0 red; at 150 an arrow at the right edge (the scale ends at +120). | |
| 1.4 | Generator: *FlashBeep* at 0. | All 8 pairs read 0.0 ms (±0.1); pattern FlashBeep; period 2.00 s; Input shows "(own output)". | |
| 1.5 | Readability: look at the page from across the room. Is it clear and easy to read? | Your judgement. Note anything to change: sizes, colours, wording, the scale. | |
| 1.6 | Make the browser window smaller, then larger. | On a desktop-sized window only the right-hand column scrolls; header, status and meters stay put. When narrow, the page becomes one scrolling column. | |

## 2. Interruptions (the cable-pull test postponed from Phase 3)

| # | Do | Pass if | Result |
|---|---|---|---|
| 2.1 | While measuring (generator FlashBeep 0), pull the SDI input cable for about 5 s. | Within about 1 s the banner is NO SIGNAL and every value blanks; nothing stays on screen as if valid. | |
| 2.2 | Plug it back in. | Readings come back and LOCK within about 6 s (3 flashes), at the same value as before (±0.1 ms). *Diagnostics → Resets* has gone up. | |
| 2.3 | Repeat 2.1–2.2 with the generator on the Sync-it clip. | As above; relock within about 3–4 s (1 s period). | |
| 2.4 | Generator *Off* with the loopback cable still connected. | Record what the card sends with the generator off and what the page says (NO SIGNAL, or NO TEST PATTERN). No stale values. | |
| 2.5 | `sudo systemctl restart avsyncd` with the page open. | The page shows NO CONNECTION within about 3 s, then recovers by itself. The generator is off after the restart: this is by design, as its state is not saved. | |
| 2.6 | Reboot the server (`sudo reboot`). | The service comes back without anyone logging in, and the calibration is kept. Set FlashBeep 0: it reads 0.0 ±0.1 ms. *Diagnostics → Input resyncs* may be 1. That is the driver start-up fault being corrected, and is expected. | |

## 3. Sync-it from the HyperDeck (Phase 4 validation)

Copy `Sync-it 50fps 1080i Apple Pro Res PCM audio.mov` to HyperDeck media, or download it again from sync-it.co.uk/support, "1080i 50". Set the HyperDeck to 1080i50 output.

| # | Do | Pass if | Result |
|---|---|---|---|
| 3.1 | Set the generator *Off*. Connect HyperDeck SDI out **directly** to the DeckLink SDI input. Play the clip with loop on. | Banner MEASURING, pattern Sync-it, period 1.00 s. Pairs carrying the clip's stereo audio read a steady value. **Record it**: this is the HyperDeck's own playout offset. Other pairs are grey. | |
| 3.2 | Stop and start playback 5 times, waiting for LOCKED each time. | Every reading is within ±1 ms of the others (record all 5). There is no reading from the clip's first burst, which has no flash. | |
| 3.3 | Let it loop past the end of the clip (60 s) at least twice. | Readings continue at the same value. At most a short ACQUIRING at the loop point. No wrong values. | |
| 3.4 | Eject and re-cue, or switch HyperDeck clips and come back. | As 3.2. | |
| 3.5 | If the HyperDeck has an audio delay setting, set +20 ms. | The reading moves by +20 ±1 ms. | |

## 4. Through the facility chain

| # | Do | Pass if | Result |
|---|---|---|---|
| 4.1 | HyperDeck Sync-it → the chain under test (embedder, frame sync, router …) → DeckLink input. | A steady reading on every pair the chain carries. The chain's offset = this reading − the value from 3.1. **Record it.** | |
| 4.2 | Pairs the embedder does not carry. | Shown grey, NO AUDIO. The other pairs lock without waiting for them. | |
| 4.3 | A pair carried on only one channel, or with the two channels routed differently, if you can set this up. | One channel only: shows "L only" or "R only". Channels more than 1 ms apart: SPLIT with both values. | |
| 4.4 | Generator FlashBeep from the card's SDI **output** through the chain and back to the input, if the chain allows a return path. | Compare with 4.1. FlashBeep measures from the card's own output, so the two should agree within about 1 ms after the HyperDeck playout offset is allowed for. | |
| 4.5 | A frame synchroniser or converter that drops or repeats frames, if available. | No wrong readings during a repeat or drop. Flashes can be malformed: see the *Malformed flashes* counter. Readings return afterwards. | |

## 5. Wrong format and edge cases

| # | Do | Pass if | Result |
|---|---|---|---|
| 5.1 | Feed 1080p25, 720p50 or 1080i59.94 (set the HyperDeck output format). | Banner WRONG FORMAT, naming the detected format; no values. Switch back to 1080i50: it relocks. | |
| 5.2 | Feed programme video with no test pattern. | NO TEST PATTERN within about 5 s; values blank. | |
| 5.3 | Feed the test pattern with the audio muted at the source. | NO AUDIO (every pair grey); no hang. | |

## 6. Cross-check (if you can borrow one)

| # | Do | Pass if | Result |
|---|---|---|---|
| 6.1 | Measure the same Sync-it feed (3.1 or 4.1) with a Hitomi MatchBox, Valid8 or Sync-it app. | They agree within about ±1 ms, plus the stated accuracy of the other instrument. This is the only test of absolute accuracy: a loopback measures the card's output and input together. | |

## 7. Command-line regression (optional, about 10 min)

Stop the service first: `sudo systemctl stop avsyncd`.

```bash
cd ~/avsync
./build/avsync_tests                         # all pass
./build/avsync_cli selftest --readings 5     # loopback cable; Overall: PASS
sudo systemctl start avsyncd
```

## Afterwards

Send me the result columns, especially the HyperDeck playout offset (3.1), its spread over the restarts (3.2), the chain offset (4.1), and any comment on the interface. Next steps after that:

- **Source zeroing / profiles:** "this HyperDeck reads X; call that zero".
- **A measurement log:** CSV per session, and an export.
- **Authentication:** a login for the web page, since anyone on the network can currently change the generator and the calibration.
- **More formats:** 1080i59.94, 1080p50, 720p50; other Sync-it clips.
