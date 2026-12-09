#!/usr/bin/env bash
set -euo pipefail
mkdir -p Sources/Resources
out=Sources/Resources/h264-probe.mp4
ffmpeg -hide_banner -loglevel warning -y \
  -f lavfi -i "testsrc2=size=628x1116:rate=30" -frames:v 120 -an \
  -c:v libx264 -profile:v baseline -pix_fmt yuv420p -preset veryfast \
  -b:v 3M -maxrate 3M -bufsize 3M -g 30 -keyint_min 30 -sc_threshold 0 -bf 0 \
  -movflags +faststart "$out"
ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,profile,width,height,avg_frame_rate,nb_frames -of default=noprint_wrappers=1 "$out"
test "$(ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of csv=p=0 "$out")" = h264
test "$(ffprobe -v error -select_streams v:0 -show_entries stream=nb_frames -of csv=p=0 "$out")" = 120

# Annex B conversion with one AUD per access unit, then length-prefixed AVC samples.
raw="$(mktemp)"
trap 'rm -f "$raw"' EXIT
ffmpeg -hide_banner -loglevel error -y -i "$out" -map 0:v:0 -c:v copy \
  -bsf:v h264_mp4toannexb,h264_metadata=aud=insert -f h264 "$raw"
python3 scripts/pack-probe-fixture.py "$raw" Sources/Resources/h264-probe.avcpack
test -s Sources/Resources/h264-probe.avcpack
