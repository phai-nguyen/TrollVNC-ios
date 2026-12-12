#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
root="$PWD"
source="$root/VNCServerSource"
output="$root/build-vnc-openh264"
mkdir -p "$output"
test "$(git -C "$source" rev-parse HEAD)" = 722c7f8f448b606130b47b6b93ae52909e2d85df
test "$(git hash-object lib/libvncserver.a)" = 9d9c66ef0e4b6742b9f5995a064fc3c7d0b3dd89
cmp include/rfb/rfb.h "$source/include/rfb/rfb.h"
cmp include/rfb/rfbproto.h "$source/include/rfb/rfbproto.h"
git -C "$source" apply "$root/scripts/libvncserver-openh264.patch"
cp lib/libvncserver.a "$output/libvncserver.a"
for member in rfbserver main; do
  xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=15.0 \
    -isysroot "$(xcrun --sdk iphoneos --show-sdk-path)" -O2 \
    -I "$root/include" -I "$root/include/jpeg" -I "$root/include/lzo" \
    -I "$source/src/common" -I "$source/src/libvncserver" -I "$source/include" \
    -c "$source/src/libvncserver/$member.c" -o "$output/patched-$member.o"
  (
    cd "$output"
    xcrun ar x "$root/lib/libvncserver.a" "$member.o"
    xcrun nm -gUj "$member.o" | LC_ALL=C sort -u > "original-$member.symbols"
    xcrun nm -gUj "patched-$member.o" | LC_ALL=C sort -u > "patched-$member.symbols"
    diff -u "original-$member.symbols" "patched-$member.symbols"
    mv "patched-$member.o" "$member.o"
    xcrun ar -r libvncserver.a "$member.o"
  )
done
xcrun ranlib "$output/libvncserver.a"
xcrun lipo "$output/libvncserver.a" -verify_arch arm64
