#!/usr/bin/env python3
"""Exercise the sample RFB transport on an IPv4 loopback socket."""
import base64
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = root / sys.argv[1]
fixture = (source / 'TV101Fixture.inc').read_text()
encoded = ''.join(re.findall(r'"([A-Za-z0-9+/=]+)"', fixture.split('tv101FixtureBase64[] =')[1]))
wire = base64.b64decode(encoded, validate=True)
expected = re.search(r'#define TV101_FIXTURE_SHA "([a-f0-9]{64})"', fixture)[1]
assert hashlib.sha256(wire).hexdigest() == expected
with tempfile.TemporaryDirectory() as tmp:
    dst = Path(tmp) / 'sample.bin'
    test = Path(tmp) / 'test-rfb'
    dst.write_bytes(wire)
    libraries = [] if sys.platform == 'darwin' else ['-lcrypto']
    platform_flags = ['-D_DARWIN_C_SOURCE'] if sys.platform == 'darwin' else []
    subprocess.run(['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', *platform_flags, '-Wall', '-Wextra', '-Werror',
                    '-Wno-deprecated-declarations', '-pthread', '-I', str(source),
                    str(root / 'tests/test-sample-rfb.c'), '-o', str(test), *libraries], check=True)
    subprocess.run([str(test), str(dst)], timeout=35, check=True)
