# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
import analyze140 as a
s=['V10.40 RFB50 client=demo phase=offer140 enabled=1']
r=['v0.3.41 RFB50 phase=transport videoClass=1']
for i,arm in enumerate([0,1,1,0]):
    n=3*i+1
    seen=(0,21,21,42)[i]
    age=7000 if i==1 else 4294967295
    sent=(0,21,42,42)[i]
    size='2208x1242' if i>1 else '1244x2212'
    tid=f'down={n} move={n+1}'
    s.append(f'V10.40 RFB50 client=demo phase=idle140 {tid} trial={i+1} arm={arm} idleUs=1500000 rxDownUs={5000+3072000*i} pulses={arm*21} sent={sent} lastUs={age} skip=0 downWaitUs=2 downReadyUs=6 downTypeUs=5 downBodyUs=4 moveWaitUs=22 moveReadyUs=4 moveTypeUs=6 moveBodyUs=7')
    r.append(f'v0.3.41 RFB50 phase=move139 {tid} size={size} idleUs=1500000 downMoveUs=45000 queueUs=150 writeUs=100 seen140={seen} age140Us={age} gesture140={i+1} txDownUs={3110000*i}')
    r.append(f'v0.3.41 RFB50 phase=gesture source=A14_REMOTE event=up gesture={i+1} frame=16 inputSpanMs={100+i*10}.000 sendSpanMs=106.125 | A14')
    for j in range(1,9):
        seq=8*i+j
        common=f'{tid} size={size} frame={seq+1} seq={seq} bytes=8000'
        t=j*18000
        s.append(f'V10.40 RFB50 client=demo phase=motion139 {common} pos={j} idr=0 downMoveUs=45000 dispatchUs=80 changeUs=16000 captureUs={t} wireUs={t+30000} encodeUs=15000 writeUs=200 holdUs=15500 replaced=0 unchanged=1 deferred=1')
        if j==1:s.append(f'V10.40 RFB50 client=demo phase=echo139 seq={seq} bytes=8000 roundUs=9700 holdUs=5000')
        r.append(f'v0.3.41 RFB50 phase=show139 {common} headerUs={t+34500} showUs={t+41700} bodyUs=1100 decodeUs=3000 gapUs=18000 qp=30 submitted=1')
s.append('V10.40 RFB50 client=demo phase=closed140 trials=4 sent=42 errors=0')
r.append('v0.3.41 RFB50 phase=closed140 offered=1 seen=42')
r.append('v0.3.41 RFB ended mode=H264')
assert a.trace.session(r+r,-1,a.RV)==r[:-1]
rows,frames,meta=a.analyze(s,r)
assert [x['arm'] for x in rows]==list('ABBA') and [x['confirmed'] for x in rows]==[1,1,0,1]
assert [v['afterLiftUs'] for v in rows]==[4850,-5150,-15150,-25150]
assert a.coherence([v['rxDownUs'] for v in rows])==1 and a.coherence([0,153600])==0
assert a.coherence([v['txDownUs'] for v in rows])<1 and a.coherence([0]) is None
assert a.analyze(s,[x for x in r if 'event=up gesture=2' not in x])[0][1]['afterLiftUs']==''
assert a.analyze(s,[x.replace('100.000','100,000') for x in r])[0][0]['afterLiftUs']==4850
assert meta['missing_positions']==0 and len(frames)==32 and rows[0]['moveToSubmitUs']==59850
assert a.analyze(s,[x for x in r if 'seq=1 ' not in x])[0][0]['moveToSubmitUs']==''
assert a.analyze([x for x in s if 'echo139 seq=1 ' not in x],r)[0][0]['late100']==''
assert a.analyze([x for x in s if 'trial=2 ' not in x],r)[0][1]['arm']==''
for left,right in [(s+s,r),(s,r+r),(s,[x.replace('gesture140=2','gesture140=1') for x in r]),
                   (s,[x.replace('100.000','10.000') for x in r]),([x.replace('trial=2 arm=1','trial=2 arm=0') for x in s],r),
                   (s,[x.replace('seen140=21','seen140=88') for x in r]),(s[:-1],r)]:
    try:a.analyze(left,right)
    except ValueError: pass
    else:raise AssertionError('accepted damaged input')
print('PASS lift IDs, 307.2 ms phase, comparable groups, absent pulse, missing first/ACK/assignment, invalid totals, both orientations')
