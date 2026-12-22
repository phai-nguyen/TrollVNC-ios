# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import plistlib

base = Path(__file__).resolve().parents[1]
def check_mode(data):
    modes = [item for item in plistlib.loads(data)["items"] if item.get("key") == "H264NativeMode"]
    assert len(modes) == 1
    assert modes[0]["default"] == 1, "Missing preference must select B"
    assert modes[0]["validValues"] == [0, 1, 2]

if __name__ == "__main__":
    check_mode((base / "prefs/TrollVNCPrefs/Resources/Root.plist").read_bytes())
    server = (base / "src/trollvncserver.mm").read_text()
    assert "static int gNativeMode = TV123Native;" in server
    assert "gNativeMode = tv123Mode(nativeMode.intValue)" in server
    print("PASS B default, A/B/C still selectable and saved preferences still loaded")
