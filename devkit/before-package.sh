#!/bin/bash

set -e

if [ "$THEOS_PACKAGE_SCHEME" = "rootless" ]; then
    /usr/libexec/PlistBuddy -c 'Set :ProgramArguments:0 /var/jb/usr/bin/trollvncserver' "$THEOS_STAGING_DIR/Library/LaunchDaemons/com.82flex.trollvnc.plist"
    /usr/libexec/PlistBuddy -c 'Set :StandardOutPath /var/jb/tmp/trollvnc-stdout.log' "$THEOS_STAGING_DIR/Library/LaunchDaemons/com.82flex.trollvnc.plist"
    /usr/libexec/PlistBuddy -c 'Set :StandardErrorPath /var/jb/tmp/trollvnc-stderr.log' "$THEOS_STAGING_DIR/Library/LaunchDaemons/com.82flex.trollvnc.plist"
fi

if [ -z "$THEBOOTSTRAP" ]; then
    exit 0
fi

# Set version information
GIT_COMMIT_COUNT=$(git rev-list --count HEAD)
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $GIT_COMMIT_COUNT" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $PACKAGE_VERSION" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/Info.plist"

# Collect executables
cp -rp "$THEOS_STAGING_DIR/usr/bin/trollvncserver" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/"
cp -rp "$THEOS_STAGING_DIR/usr/bin/trollvncmanager" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/"

# Collect bundle resources
cp -rp "$THEOS_STAGING_DIR/Library/PreferenceBundles/TrollVNCPrefs.bundle" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/"
rm -f "$THEOS_STAGING_DIR/Applications/TrollVNC.app/TrollVNCPrefs.bundle/TrollVNCPrefs"
cp -rp "$THEOS_STAGING_DIR/usr/share/trollvnc/webclients" "$THEOS_STAGING_DIR/Applications/TrollVNC.app/"

# Remove unused files
rm -rf "${THEOS_STAGING_DIR:?}/usr"
rm -rf "${THEOS_STAGING_DIR:?}/Library"

# Exercise the actual Security.framework format on the host before packaging.
(
    unset SDKROOT IPHONEOS_DEPLOYMENT_TARGET
    hostdir=$(mktemp -d)
    trap 'rm -rf "$hostdir"' EXIT
    xcrun --sdk macosx clang -fobjc-arc -framework Security -framework Foundation \
        tests/test-audio-security.m -o "$hostdir/security"
    "$hostdir/security"
    for name in test-audio test-audio-pcm test-audio-consent; do
        xcrun --sdk macosx clang -std=c11 -Wall -Wextra -Werror "tests/$name.c" -o "$hostdir/$name"
        "$hostdir/$name"
    done
)

# Only the TrollStore app contains the user-initiated ReplayKit upload extension.
appex="$THEOS_STAGING_DIR/Applications/TrollVNC.app/PlugIns/TV128Audio.appex"
mkdir -p "$appex"
cp audio/Info.plist "$appex/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion $GIT_COMMIT_COUNT" "$appex/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $PACKAGE_VERSION" "$appex/Info.plist"
plutil -lint "$appex/Info.plist"
xcrun --sdk iphoneos clang -target arm64-apple-ios15.0 -fapplication-extension \
    -isysroot "$(xcrun --sdk iphoneos --show-sdk-path)" -fobjc-arc -fblocks -O2 \
    -framework UIKit -framework AVFoundation -framework ReplayKit -framework CoreMedia -framework AudioToolbox \
    -framework Foundation -framework Security -Wl,-e,_NSExtensionMain \
    audio/TV128Broadcast.m -o "$appex/TV128Audio"
test -x "$appex/TV128Audio"
ldid -Saudio/Audio.entitlements "$appex"

# A recursive sign replaces extension entitlements with those of the main app.
# Sign the enclosing resources without changing any of the signed executables.
ldid -w -Sapp/TrollVNC/TrollVNC/TrollVNC.entitlements "$THEOS_STAGING_DIR/Applications/TrollVNC.app"
python3 - "$appex/TV128Audio" <<'PYTHON'
import pathlib, plistlib, subprocess, sys
actual = plistlib.loads(subprocess.check_output(["ldid", "-e", sys.argv[1]]))
expected = plistlib.loads(pathlib.Path("audio/Audio.entitlements").read_bytes())
if actual != expected:
    raise SystemExit("ReplayKit extension entitlements changed after signing")
print("PASS separate TrollVNC and ReplayKit entitlements")
PYTHON
