"""Check the two physical outputs and absence of a second capture path."""
from pathlib import Path
import unittest

class AudioRoute(unittest.TestCase):
    def test_picker(self):
        panel = Path("audio/TV129Panel.inc").read_text()
        for label in ("Chỉ A11", "Chỉ A14", "AVRoutePickerView", "AVAudioSessionRouteChangeNotification"):
            self.assertIn(label, panel)
        for old in ("RPSystemBroadcastPickerView", "Cả hai", "outputVolume", "tv128Control"):
            self.assertNotIn(old, panel)
    def test_no_legacy_sender(self):
        source = Path("src/trollvncserver.mm").read_text()
        for old in ("TV128Peer", "tv128Reply", "[TVA1]", "tv128Extension"):
            self.assertFalse(old in source)
        self.assertNotIn("TV128Broadcast",Path("devkit/before-package.sh").read_text())
        self.assertIn("AVKit.framework",Path("app/TrollVNC/TrollVNC.xcodeproj/project.pbxproj").read_text())

if __name__ == "__main__":
    unittest.main()
