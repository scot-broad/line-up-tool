#!/usr/bin/env python3
"""Analyse a test clip's flash and audio-burst structure (pure Python, no numpy).

Inputs are made with ffmpeg (see docs/patterns/syncit.md):
  fields.gray : per-field luma, W x H 8-bit, top field first (fieldorder=tff,separatefields)
  audio.s16   : interleaved signed 16-bit PCM at 48 kHz

Usage: analyse_clip.py fields.gray W H audio.s16 CHANNELS [--fps 25]
Prints: flash fields, audio bursts (onset, end, peak, frequency) per channel, and the
pairing of each flash with the nearest burst, in ms (positive = audio late).
"""
import argparse
import math
import struct
import sys


def fields(path, w, h):
    size = w * h
    with open(path, "rb") as f:
        while True:
            b = f.read(size)
            if len(b) < size:
                return
            yield b


def analyse_video(path, w, h, white=180):
    out = []
    for i, b in enumerate(fields(path, w, h)):
        # central half of the picture, as FieldAnalyser does
        x0, x1, y0, y1 = w // 4, 3 * w // 4, h // 4, 3 * h // 4
        n = whites = total = 0
        for y in range(y0, y1):
            row = b[y * w + x0 : y * w + x1]
            total += sum(row)
            whites += sum(1 for v in row if v >= white)
            n += len(row)
        out.append((i, total / n, whites / n))
    return out


def analyse_audio(path, channels, rate=48000, block=48, thresh_db=-40.0):
    with open(path, "rb") as f:
        raw = f.read()
    count = len(raw) // (2 * channels)
    samples = struct.unpack("<%dh" % (count * channels), raw[: count * channels * 2])
    thresh = 32768 * 10 ** (thresh_db / 20)
    bursts = {c: [] for c in range(channels)}
    for c in range(channels):
        x = samples[c::channels]
        inside = False
        start = 0
        for i in range(0, count, block):
            peak = max(abs(v) for v in x[i : i + block]) if i + block <= count else 0
            if peak >= thresh and not inside:
                inside = True
                # refine onset to the first sample above threshold within the block
                start = next((j for j in range(i, i + block) if abs(x[j]) >= thresh), i)
            elif peak < thresh and inside:
                inside = False
                end = max(j for j in range(i - block, i) if abs(x[j]) >= thresh)
                seg = x[start : end + 1]
                pk = max(abs(v) for v in seg)
                zc = sum(1 for a, b in zip(seg, seg[1:]) if (a < 0) != (b < 0))
                dur = (end - start + 1) / rate
                freq = zc / 2 / dur if dur > 0 else 0
                rms = math.sqrt(sum(v * v for v in seg) / len(seg))
                bursts[c].append((start, end, pk, freq, rms))
    return count, bursts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("fields")
    ap.add_argument("w", type=int)
    ap.add_argument("h", type=int)
    ap.add_argument("audio")
    ap.add_argument("channels", type=int)
    ap.add_argument("--fps", type=float, default=25.0)
    a = ap.parse_args()

    field_s = 1 / (2 * a.fps)
    vid = analyse_video(a.fields, a.w, a.h)
    print("fields: %d (%.3f s)" % (len(vid), len(vid) * field_s))
    lumas = sorted(v[1] for v in vid)
    print("mean luma: min %.1f median %.1f max %.1f" % (lumas[0], lumas[len(lumas) // 2], lumas[-1]))
    flashes = [v for v in vid if v[2] >= 0.9]
    partial = [v for v in vid if 0.2 <= v[2] < 0.9]
    print("white fields (>=90%%): %d   partial fields: %d" % (len(flashes), len(partial)))
    for v in partial[:20]:
        print("  partial field %d (frame %d.%d) luma %.1f white %.2f" % (v[0], v[0] // 2, v[0] % 2, v[1], v[2]))
    # group consecutive white fields into flash events
    events = []
    for v in flashes:
        if events and v[0] == events[-1][-1] + 1:
            events[-1].append(v[0])
        else:
            events.append([v[0]])
    print("flash events: %d" % len(events))
    for e in events[:8]:
        print("  fields %s -> frame %d field %d, %d field(s), t=%.3f s"
              % (e, e[0] // 2, e[0] % 2 + 1, len(e), e[0] * field_s))
    if len(events) > 1:
        gaps = sorted({(b[0] - a_[0]) for a_, b in zip(events, events[1:])})
        print("flash spacing (fields): %s" % gaps)
    lengths = sorted({len(e) for e in events})
    print("flash lengths (fields): %s" % lengths)

    count, bursts = analyse_audio(a.audio, a.channels)
    print("\naudio: %d samples/channel (%.3f s)" % (count, count / 48000))
    for c, bl in bursts.items():
        print("channel %d: %d bursts" % (c + 1, len(bl)))
        for s, e, pk, f, rms in bl[:6]:
            print("  %8d-%8d  t=%.4f s  len %.2f ms  peak %.1f dBFS  rms %.1f dBFS  ~%.0f Hz"
                  % (s, e, s / 48000, (e - s + 1) / 48, 20 * math.log10(pk / 32768),
                     20 * math.log10(max(rms, 1) / 32768), f))
        if len(bl) > 1:
            sp = sorted({round((b[0] - a_[0]) / 48, 1) for a_, b in zip(bl, bl[1:])})
            print("  spacing ms: %s" % sp[:10])
        lens = sorted({round((e - s + 1) / 48, 1) for s, e, *_ in bl})
        print("  lengths ms: %s" % lens[:10])

    # pair each flash with the nearest burst start on each channel
    print("\npairing (burst onset - first white field start), ms:")
    for c, bl in bursts.items():
        offs = []
        for e in events:
            ft = e[0] * field_s * 48000
            if not bl:
                break
            near = min(bl, key=lambda b: abs(b[0] - ft))
            offs.append((near[0] - ft) / 48)
        if offs:
            print("  ch%d: n=%d min %+.3f max %+.3f first %s"
                  % (c + 1, len(offs), min(offs), max(offs), ["%+.2f" % o for o in offs[:6]]))


if __name__ == "__main__":
    sys.exit(main())
