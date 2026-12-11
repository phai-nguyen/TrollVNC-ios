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
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=15.0 \
  -isysroot "$(xcrun --sdk iphoneos --show-sdk-path)" -O2 \
  -I "$root/include" -I "$root/include/jpeg" -I "$root/include/lzo" \
  -I "$source/src/common" -I "$source/src/libvncserver" -I "$source/include" \
  -c "$source/src/libvncserver/rfbserver.c" -o "$output/rfbserver.o"
(
  cd "$output"
  mv rfbserver.o patched-rfbserver.o
  xcrun ar x "$root/lib/libvncserver.a" rfbserver.o
  mv rfbserver.o original-rfbserver.o
  mv patched-rfbserver.o rfbserver.o
)
# Refuse to replace the member if any original public symbol would be lost.
for member in original-rfbserver rfbserver; do
  test -s "$output/$member.o"
done
for member in original-rfbserver rfbserver; do
  xcrun nm -gUj "$output/$member.o" | LC_ALL=C sort -u > "$output/$member.symbols"
done
diff -u "$output/original-rfbserver.symbols" "$output/rfbserver.symbols"
cp lib/libvncserver.a "$output/libvncserver.a"
xcrun ar -r "$output/libvncserver.a" "$output/rfbserver.o"
xcrun ranlib "$output/libvncserver.a"
xcrun lipo -verify_arch arm64 "$output/libvncserver.a"
