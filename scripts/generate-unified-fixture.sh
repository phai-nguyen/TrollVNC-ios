#!/usr/bin/env bash
# Manual provenance command only. CI uses the committed frozen include, never regenerates it.
set -euo pipefail
raw=$(mktemp)
trap 'rm -f "$raw"' EXIT
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i 'smptebars=size=628x1116:rate=30' \
  -f lavfi -i 'testsrc2=size=96x96:rate=30' \
  -filter_complex '[0:v][1:v]overlay=x=40:y=40:shortest=1' \
  -frames:v 120 -an -c:v libx264 -profile:v baseline -pix_fmt yuv420p \
  -preset veryfast -crf 26 -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 \
  -color_range tv -colorspace bt709 -color_trc bt709 -color_primaries bt709 \
  -bsf:v h264_metadata=aud=insert -f h264 "$raw"
python3 scripts/pack-unified-fixture.py "$raw" "${1:?Output include path required}"
