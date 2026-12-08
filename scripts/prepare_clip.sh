#!/usr/bin/env bash
# Decode part of a 1080i50 test clip into the raw files `avsync_cli generate --clip` plays.
#
#   scripts/prepare_clip.sh CLIP.mov PREFIX [FIRST_FRAME] [FRAMES]
#
# Writes PREFIX.uyvy (8-bit UYVY frames) and PREFIX.s16 (16-bit PCM, the clip's channels).
# Default: 250 frames (10 s) from frame 25, which for the Sync-it clip starts on a flash
# and holds 10 flashes. Each second of video takes about 100 MB.
set -euo pipefail
clip=$1 prefix=$2 first=${3:-25} count=${4:-250}
command -v ffmpeg >/dev/null || { echo "ffmpeg is not installed (sudo apt install ffmpeg)" >&2; exit 1; }
last=$((first + count - 1))
ffmpeg -v error -y -i "$clip" -vf "select=between(n\,$first\,$last),setpts=N/25/TB" -frames:v "$count" \
    -pix_fmt uyvy422 -f rawvideo "$prefix.uyvy"
ffmpeg -v error -y -i "$clip" -map 0:a:0 \
    -af "atrim=start_sample=$((first * 1920)):end_sample=$(((last + 1) * 1920)),asetpts=N/SR/TB" \
    -f s16le "$prefix.s16"
echo "Wrote $prefix.uyvy ($count frames) and $prefix.s16"
