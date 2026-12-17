#!/bin/bash

set -e
if [ -z "$THEBOOTSTRAP" ]; then
    exit 0
fi

cd "$(dirname "$0")"/.. || exit 1

# Theos may convert plists and strings after before-package. Sign a fresh
# copy of the final staged files, leaving the package staging area intact.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -Rp "$THEOS_STAGING_DIR/Applications" "$work/Payload"
app="$work/Payload/TrollVNC.app"
test ! -d "$app/PlugIns/TV128Audio.appex"
ldid -w -Sapp/TrollVNC/TrollVNC/TrollVNC.entitlements "$app"
(cd "$work" && zip -yqr TrollVNC.tipa Payload)
python3 tests/verify-tipa.py "$work/TrollVNC.tipa"
mv "$work/TrollVNC.tipa" "packages/TrollVNC_$PACKAGE_VERSION.tipa"
