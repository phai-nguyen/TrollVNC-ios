#!/usr/bin/env python3
"""Freeze a synthetic Annex B stream into offline encoding-50 updates (no network)."""
import base64
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

raw = Path(sys.argv[1]).read_bytes()
out = Path(sys.argv[2])
nals = [n.rstrip(b'\0') for n in re.split(rb'\x00\x00(?:\x00)?\x01', raw)[1:]]
frames, current = [], []
for nal in nals:
    if not nal:
        raise ValueError('empty NAL')
    if nal[0] & 31 == 9 and current:
        frames.append(current)
        current = []
    current.append(nal)
if current:
    frames.append(current)
assert len(frames) == 120
u32 = lambda x: struct.pack('>I', x)
def update(payload, flags):
    return b'\0\0\0\1' + struct.pack('>HHHHiII', 0, 0, 628, 1116, 50, len(payload), flags) + payload

packets = [update(b'', 2), update(b'', 0x80000000)]
elementary = bytearray()
for i, frame in enumerate(frames):
    types = [n[0] & 31 for n in frame]
    assert any(t in (1, 5) for t in types)
    if i % 30 == 0:
        assert 7 in types and 8 in types and 5 in types
    payload = b''.join(b'\0\0\0\1' + n for n in frame)
    elementary.extend(payload)
    packets.append(update(payload, 1 if i % 30 == 0 else 0))
blob = b''.join(packets)
sha = hashlib.sha256(blob).hexdigest()
stream_sha = hashlib.sha256(elementary).hexdigest()
b64 = base64.b64encode(blob).decode()
lines = ['// SPDX-License-Identifier: GPL-2.0-only',
         '// Frozen synthetic fixture. Generated once; CI verifies, never re-encodes.',
         '#define TV101_CASE_ID "TVNC-OH264-50-001"',
         '#define TV101_FIXTURE_SHA "' + sha + '"',
         '#define TV101_STREAM_SHA "' + stream_sha + '"',
         'static const char tv101FixtureBase64[] =']
lines += ['"' + b64[i:i+100] + '"' for i in range(0, len(b64), 100)]
lines += [';', '']
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text('\n'.join(lines))
print(json.dumps(dict(caseID='TVNC-OH264-50-001', fixtureSHA256=sha,
                     bitstreamSHA256=stream_sha, bytes=len(blob), updates=122, frames=120,
                     resetAll=1, resetContext=4, ignoredFlagUpdates=1), indent=2))
