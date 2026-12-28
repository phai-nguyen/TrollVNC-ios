# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
import analyze141 as api
sv='V10.41 RFB50 client=test phase='
rv='v0.3.41 RFB50 phase='
server=[sv+'offer140 enabled=1']
rx=[rv+'transport videoClass=1']
for q in range(1,5):
    d=3*q
    h=f'down={d} move={d+1}'
    n=q*80
    on=q in (2,3)
    server.append(sv+f'idle140 {h} quality={q} travelPx=135 spanUs=107000 trial={q} arm=1 idleUs=5145000 rxDownUs={q*6000000} pulses=80 sent={n} lastUs=41000 skip=0 downWaitUs=20 downReadyUs=2 downTypeUs=3 downBodyUs=4 moveWaitUs=12 moveReadyUs=6 moveTypeUs=1 moveBodyUs=3')
    rx.extend([rv+f'move139 {h} size=2208x1242 idleUs=5132000 downMoveUs=14000 queueUs=123 writeUs=233 seen140={n} age140Us=40000 gesture140={q} txDownUs={q*6000000}',rv+f'gesture event=up gesture={q} inputSpanMs=110.000'])
    for j in range(1,17):
        seq=q*16+j
        key=int(j==(9 if on else 1))
        rem=int(on and j<=8)
        common=f'seq={seq} frame={seq+1} bytes={40000 if key else 9000}'
        server.append(sv+f'key141 move={d+1} quality={q} pos={j} {common} due={int(key or rem)} force={key} defer={rem} pay={int(on and j==9)} idr={key} gapUs={32000 if key else 18000} encUs=16400 writeUs=200 bps=10000000 drops=0')
        common+=f' {h} size=2208x1242'
        t=18000*j
        if j<=8:server.append(sv+f'motion139 {common} pos={j} idr={key} downMoveUs=14100 dispatchUs=200 changeUs=10000 captureUs={t} wireUs={t+22000} encodeUs=16200 writeUs=150 holdUs=17000 replaced=1 unchanged=1 deferred=1')
        if j<=12:rx.append(rv+f'show139 {common} headerUs={t+26000} showUs={t+31200} bodyUs=400 decodeUs=3900 qp={23+j} submitted=1')
server.append(sv+'closed140 trials=4 sent=320 errors=0')
rx.append(rv+'closed140 offered=1 seen=320')
rx.append('v0.3.41 RFB ended mode=H264')
rows,frames,meta,shots=api.analyze(server,rx)
assert len(frames)==32 and len(shots)==64 and meta['seen']==320
assert [v['arm'] for v in rows]==list('ABBA')
assert all(v['pulseArm']=='B' and v['aligned'] and v['confirmed'] and v['primary'] and v['lateQP']==30 for v in rows)
assert all(v['qp9to12']==33.5 and v['nExtra']==4 and v['maxStep9to12Us']==18000 for v in rows)
assert shots[8]['rxQP']==32 and 'rxQP' not in shots[12]
assert api.analyze(server,[e for e in rx if 'show139 seq=26 ' not in e])[0][0]['nExtra']==1
try:api.analyze(server,[e.replace('seq=25 frame=26','seq=25 frame=27') for e in rx])
except ValueError:pass
else:raise AssertionError('bad tail accepted')
assert [v['firstIDRPos'] for v in rows]==[1,9,9,1]
assert [v['tailOver25'] for v in rows]==[0,1,1,0]
assert [v['payPos'] for v in rows]==['',9,9,'']
assert all(v['nTail']==8 and not v['issues'] for v in rows)
few=api.analyze([e for e in server if 'pos=16 ' not in e],[e for e in rx if 'show139 seq=33 ' not in e])[0]
assert few[1]['moveToSubmitUs']=='' and few[1]['bytes8']=='' and not few[1]['aligned'] and few[1]['nTail']==7
assert 'short-tail' in few[1]['issues']
assert api.analyze([e for e in server if 'key141' not in e],rx)[0][2]['arm']=='B'
for bad in [server+server[2:3], [e.replace('defer=0','defer=1') for e in server],
            [e.replace('quality=2','quality=1') for e in server],
            [e.replace('force=1 defer=0 pay=1 idr=1','force=1 defer=0 pay=1 idr=0') for e in server],
            [e.replace('bytes=9000','bytes=1') if 'key141' in e else e for e in server],
            [e.replace('V10.41','V10.40') for e in server]]:
    try:api.analyze(bad,rx)
    except ValueError:continue
    raise AssertionError('invalid data accepted')
print('PASS V10.41 matched IDs, constant pulses, ABBA, QP, missing first, delayed spike, incomplete tails and wrong log rejection')
