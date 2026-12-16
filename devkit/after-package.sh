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
appex="$app/PlugIns/TV128Audio.appex"
ldid -Saudio/Audio.entitlements "$appex"

# A recursive sign replaces extension entitlements with those of the main app.
# Sign the enclosing resources without changing any of the signed executables.
ldid -w -Sapp/TrollVNC/TrollVNC/TrollVNC.entitlements "$app"
python3 - "$appex/TV128Audio" <<'PYTHON'
import pathlib, plistlib, subprocess, sys
actual = plistlib.loads(subprocess.check_output(["ldid", "-e", sys.argv[1]]))
expected = plistlib.loads(pathlib.Path("audio/Audio.entitlements").read_bytes())
if actual != expected:
    raise SystemExit("ReplayKit extension entitlements changed after signing")
print("PASS separate TrollVNC and ReplayKit entitlements")
PYTHON

(cd "$work" && zip -yqr TrollVNC.tipa Payload)
python3 tests/verify-tipa.py "$work/TrollVNC.tipa"
mv "$work/TrollVNC.tipa" "packages/TrollVNC_$PACKAGE_VERSION.tipa"
