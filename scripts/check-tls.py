#!/usr/bin/env python3
"""macOS Network.framework integration test using production TLS/RFB adapters."""
from pathlib import Path
import base64
import re
import subprocess
import sys
import tempfile
root = Path(__file__).resolve().parents[1]
source = root / sys.argv[1]
encoded = ''.join(re.findall(r'"([A-Za-z0-9+/=]+)"', (source / 'TV101Fixture.inc').read_text().split('tv101FixtureBase64[] =')[1]))
with tempfile.TemporaryDirectory() as tmp:
    sample = Path(tmp) / 'fixture.bin'
    sample.write_bytes(base64.b64decode(encoded, validate=True))
    executable = Path(tmp) / 'tls-test'
    subprocess.run(['xcrun', 'clang', '-fobjc-arc', '-fblocks', '-Wall', '-Wextra', '-Wno-unused-parameter',
                    '-Wno-deprecated-declarations', '-I', str(source), str(root / 'tests/test-tls.m'),
                    '-framework', 'Foundation', '-framework', 'Network', '-framework', 'Security',
                    '-o', str(executable)], check=True)
    subprocess.run([str(executable), str(sample)], timeout=60, check=True)
