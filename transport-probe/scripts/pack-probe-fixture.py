#!/usr/bin/env python3
"""Pack a CI-generated local AVC test stream into bounded length-prefixed samples."""
import re, struct, sys
from pathlib import Path

raw = Path(sys.argv[1]).read_bytes()
nals = re.split(rb'\x00\x00(?:\x00)?\x01', raw)
if nals[0].strip(b'\0'):
    raise ValueError("unexpected bytes before start code")
sps, pps, frames, current = None, None, [], []
started = False

def flush():
    if current:
        types = [x[0] & 31 for x in current]
        if not any(t in (1, 5) for t in types):
            raise ValueError("access unit lacks VCL")
        frames.append((types, b''.join(struct.pack('>I', len(n)) + n for n in current)))

for n in nals[1:]:
    if not n:
        continue
    t = n[0] & 31
    if t == 9:
        flush()
        current = []
        started = True
    elif t in (7, 8):
        previous = sps if t == 7 else pps
        if previous is not None and previous != n:
            raise ValueError("parameter set changed")
        if t == 7: sps = n
        else: pps = n
    elif t in (1, 5, 6):
        if not started and t in (1, 5):
            raise ValueError("missing AUD before VCL")
        if started: current.append(n)
flush()
if not sps or not pps or len(frames) != 120 or 5 not in frames[0][0]:
    raise ValueError(f"invalid fixture: frames={len(frames)}, SPS={bool(sps)}, PPS={bool(pps)}")
if len(sps) > 65536 or len(pps) > 65536 or any(len(x[1]) > 2*1024*1024 for x in frames):
    raise ValueError("fixture exceeds probe bounds")
def field(x):
    return struct.pack('>I', len(x)) + x
blob = b'TVP1' + field(sps) + field(pps) + struct.pack('>I', len(frames)) + b''.join(field(x[1]) for x in frames)
Path(sys.argv[2]).write_bytes(blob)
print(f"TVP1: frames={len(frames)} SPS={len(sps)} PPS={len(pps)} firstIDR=1 bytes={len(blob)}")
