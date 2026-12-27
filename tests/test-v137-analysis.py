# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import sys, runpy, tempfile
base=Path(__file__).resolve().parents[1]
api=runpy.run_path(str(base/'scripts/analyze137.py'))
lines=list(sys.stdin)
r,last=api['read'](lines)
assert len(r)==240 and r[5]['unchanged']==1 and r[5]['ticks']==2
assert r[19]['replaced']==1 and r[99]['ticks']==0 and r[100]['ticks']==2
assert sum(t['path']=='handoff' for t in r)==80
assert sum(bool(t['flags']&1024) for t in r)==20
assert len(list(api['transitions'](r)))==238
assert r[5]['flags']&512 and not r[2]['flags']&512
assert r[5]['flags']&256 and not r[4]['flags']&256
assert not r[0]['flags']&32 and not r[99]['flags']&32
assert max(len(x) for x in lines)<850
for bad in [[s.replace('earlyWritten=20','earlyWritten=19') for s in lines],
            [s.replace('earlyMode=1','earlyMode=0') for s in lines],
            [s.replace('earlyMoved=20','earlyMoved=81') for s in lines],
            [s.replace('V10.39','V10.37') for s in lines],
            lines[1:],lines[:-1],lines+lines,[lines[0]]+lines,
            [s.replace('maxAgeMs=18.999','maxAgeMs=19.1') for s in lines],
            [s.replace('olderTotal=0','olderTotal=1') for s in lines],
            [s.replace('enabled=1','enabled=0') for s in lines],
            [s.replace('over33Total=120','over33Total=119') for s in lines],
            [s.replace('capWireP95Ms=34','capWireP95Ms=32') for s in lines]]:
    try:
        api['read'](bad)
        raise AssertionError('invalid trace accepted')
    except ValueError:
        pass
with tempfile.TemporaryDirectory() as d:
    s=Path(d)/'s'; a=Path(d)/'a'
    s.write_text('V10.39 RFB50 client=abc phase=pushAck seq=120 refresh=0 reserveToAckMs=24 receiverHoldUs=2500\n'
                 'V10.39 RFB50 client=abc phase=framePath seq=120 payload=708 capToReserveMs=19.02 capToWireMs=33\n')
    a.write_text('v0.3.38 RFB50 phase=push seq=120 frame=122 payload=708 serverMs=13.97\n'
                 'v0.3.38 RFB50 phase=framePath seq=120 frame=122 bytes=708 submitted=1 bodyMs=1 readToSubmitMs=7\n')
    assert api['join'](r,s,a,'abc')==1
    assert r[119]['minSubmitMs']==40.98 and r[119]['maxSubmitMs']==48.54
print('PASS V10.39 timing batches, exact 33ms boundary, gaps, partial batches, log validation and A14 join')
