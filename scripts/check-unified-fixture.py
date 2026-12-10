#!/usr/bin/env python3
"""Verify frozen fixture identity and exercise the actual C reader on the host."""
import base64
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = root / sys.argv[1]
text = (source / 'TV101Fixture.inc').read_text()
expected = re.search(r'#define TV101_FIXTURE_SHA "([a-f0-9]{64})"', text)[1]
stream_expected = re.search(r'#define TV101_STREAM_SHA "([a-f0-9]{64})"', text)[1]
encoded = ''.join(re.findall(r'"([A-Za-z0-9+/=]+)"', text.split('tv101FixtureBase64[] =')[1]))
blob = base64.b64decode(encoded, validate=True)
assert hashlib.sha256(blob).hexdigest() == expected
changed = blob[:-1] + bytes([blob[-1] ^ 1])
assert hashlib.sha256(changed).hexdigest() != expected
pos, stream = 0, bytearray()
while pos < len(blob):
    size = struct.unpack_from('>I', blob, pos + 16)[0]
    stream += blob[pos+24:pos+24+size]
    pos += 24 + size
assert pos == len(blob) and hashlib.sha256(stream).hexdigest() == stream_expected
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    fixture, executable = tmp / 'fixture.bin', tmp / 'test-open-h264'
    fixture.write_bytes(blob)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1',
                    '-I', str(source), str(root/'tests/test-open-h264.c'), '-o', str(executable)], check=True)
    subprocess.run([str(executable), str(fixture)], check=True)
print(f'caseID=TVNC-OH264-50-001 fixtureBytes={len(blob)} fixtureSHA256={expected} bitstreamSHA256={stream_expected}')
