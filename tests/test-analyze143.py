# SPDX-License-Identifier: GPL-2.0-only
from pathlib import Path
import runpy
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
from analyze141 import analyze
from analyze142 import analyze as probes
data=runpy.run_path(str(Path(__file__).with_name('test-analyze142.py')))
prefix='V10.43 RFB50 client=test phase='
rxprefix='v0.3.41 RFB50 phase='
assert probes([s.replace('V10.42','V10.43') for s in data['rows']])==probes(data['rows'])
server=[prefix+'offer140 enabled=1 capMs=12000 renewOnDown=1']
receiver=[rxprefix+'transport videoClass=1']
for i,gap in enumerate((500000,9100000,14200000)):
    down=i*3+1
    common=f'down={down} move={down+1} idleUs={gap}'
    sent=[1790,1960,2198][i]
    rx=[230000000,240000000,255000000][i]
    age=30000 if i<2 else 2300000
    server.append(prefix+f'idle140 {common} trial={i+1} arm=1 rxDownUs={rx} pulses={min(238,gap//55000)} sent={sent} lastUs={age} skip=0 downWaitUs=2 downReadyUs=1 downTypeUs=5 downBodyUs=4 moveWaitUs=8 moveReadyUs=1 moveTypeUs=1 moveBodyUs=7 quality=0 travelPx=100 spanUs=70000 up={down+2} wireIdleUs={gap} rxMoveUs=120 wasLive=1')
    receiver.append(rxprefix+f'gesture event=down gesture={i+1} frame=9')
    receiver.append(rxprefix+f'move139 {common} size=1244x2212 downMoveUs=21000 queueUs=20 writeUs=200 seen140={sent} age140Us={age} gesture140={i+1} txDownUs={rx}')
server.append(prefix+'closed140 trials=3 sent=2198 errors=0 renewals=3 attempts=2210 tailSent=95 elapsedMs=256000')
receiver.append(rxprefix+'closed140 offered=1 seen=2198')
def join(s,r):
    return analyze(s,r,sv='V10.43')
rows,frames,stats,shots=join(server,receiver)
assert not frames and not shots and stats['noFrameBeforeNextDown']==2 and stats['missingNextDown']==1
assert [r['confirmed'] for r in rows]==[1,1,0] and [r['past1800'] for r in rows]==[0,1,1]
assert [r['idleBand'] for r in rows]==['under8','8to12','12plus']
assert all(r['moveToSubmitUs']=='' and r['rxMoveUs']==120 for r in rows)
for k,v in [('elapsedMs=256000','elapsedMs=1000'),('attempts=2210','attempts=5'),
            ('up=6','up=4'),('rxMoveUs=120','rxMoveUs=80000'),('renewOnDown=1','renewOnDown=0'),
            ('renewals=3','renewals=0'),('trials=3 sent=2198','trials=3 sent=2189')]:
    try: join([s.replace(k,v) for s in server],receiver)
    except ValueError:pass
    else:raise AssertionError(k)
print('PASS V10.43 after 1800, long idle bands, input-only traces, no invented frame or latency, invalid counts')
