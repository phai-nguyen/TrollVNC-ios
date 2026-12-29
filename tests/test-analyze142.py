# SPDX-License-Identifier: GPL-2.0-only
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'scripts'))
from analyze142 import analyze
from analyze141 import analyze as join
import runpy
prefix='V10.42 RFB50 client=sample phase='
rows=[prefix+s for s in [
    'motion139 move=4 seq=33 pos=1 dispatchUs=176 changeUs=16767 captureUs=16767',
    'onset142 move=4 seq=33 matched=1 ticks=2 firstDelayNs=591000 remainingNs=16000000 longestNs=16000000 checkNs=1000',
    'timing137 n=2 us=1,194,100,0,100,1000,800,10,790,10,40,1200,1000,0,0,0|2,226,100,0,100,1000,800,10,790,10,40,1200,1000,2,0,1',
    'probe142 p=1 q=2 matched=1 lost=1 readyNs=15500000 tickNs=16600000 discardNs=23000000 packNs=18800000 writeEndNs=19000000 releaseNs=19200000',
    'handoff136 enabled=1 limitMs=19 movedTotal=0 writtenTotal=0 maxAgeMs=0 olderTotal=0 samplesTotal=2 capWireP95Ms=1 over33Total=0 earlyMode=1 earlyMoved=0 earlyWritten=0 final=1']]
ticks,losses,stats=analyze(rows)
assert len(ticks)==1 and stats['replaced']==stats['matchedDiscards']==1
assert [r['onlyPack'] for r in losses]==[1,0]
assert analyze(rows[:2])[0]==ticks
assert not analyze([s.replace('matched=1','matched=0') for s in rows])[1]
for bad in [rows+rows[:1],rows[:-1],rows[1:],rows+[rows[0].replace('sample','other')],
            [s.replace('591000','601000') for s in rows],[s.replace('lost=1','lost=2') for s in rows],
            [s.replace('V10.42','V10.41') for s in rows]]:
    try: analyze(bad)
    except ValueError: pass
    else: raise AssertionError('bad sample accepted')
fixture=runpy.run_path(str(Path(__file__).with_name('test-analyze141.py')))
logs=[s.replace('V10.41','V10.42') for s in fixture['server']]
assert join(logs,fixture['rx'],sv='V10.42')==join(fixture['server'],fixture['rx'])
print('PASS V10.42 matched and missing ticks, replacement timing, 19ms limits and Receiver v0.3.41')
