# SPDX-License-Identifier: GPL-2.0-only
import runpy
from pathlib import Path
api=runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/analyze139.py'))
join=api['join']
for sz in ('2208x1242','1244x2212'):
    a=[];r=[]
    common='down=4 move=5 size='+sz
    r.append('v0.3.40 RFB50 phase=move139 '+common+' idleUs=1510000 downMoveUs=36000 queueUs=300 writeUs=80')
    for i in range(8):
        idf=common+f' frame={302+i} seq={301+i} bytes={8000+i}'
        a.append('V10.39 RFB50 client=bbb phase=motion139 '+idf+f' pos={i+1} idr=0 downMoveUs=36900 dispatchUs=190 changeUs=15000 captureUs={15000+i*16667} wireUs={45000+i*16667} encodeUs=16000 writeUs=110 holdUs=16400 replaced=4 unchanged=24 deferred=1 lines=0')
        r.append('v0.3.40 RFB50 phase=show139 '+idf+f' headerUs={52000+i*16667} showUs={59000+i*16667} bodyUs=400 decodeUs=3600 gapUs=16667 qp={25+i} submitted=1')
    a.append('V10.39 RFB50 client=bbb phase=echo139 seq=301 bytes=8000 roundUs=11000 holdUs=5800')
    rows,m=join(a,r)
    assert not m and len(rows)==8
    assert rows[0]['moveToSubmitUs']==59300 and rows[1]['submitStepUs']==16667
    assert (rows[0]['inputMinUs'],rows[0]['inputMaxUs'])==(1796,7004)
    assert rows[1]['inputMinUs']=='' and rows[0]['firstSliceQP']==25
    assert not join(a,r[:1]+r[2:])[0][0]['pos']==1
    assert join(a,r[:1]+r[2:])[0][0]['submitStepUs']==''
    assert join(a,r[:-1])[1]==[(5,8,'no matching submit')]
    assert join(a[:-1],r)[0][0]['inputMinUs']==''
    assert api['session'](['v0.3.40 RFB50 phase=transport x',' RFB ended ']+r+[' RFB ended '],-1)==r
    for bad in [a+a,[v.replace('bytes=8000','bytes=8009') for v in a],
                [v.replace('changeUs=15000','changeUs=40') for v in a],
                [v.replace('roundUs=11000','roundUs=900') for v in a],[]]:
        try: join(bad,r)
        except ValueError: pass
        else: raise AssertionError('bad input accepted')
print('PASS synthetic logs in both orientations, missing first/last frames, incomplete ACK, duplicate and mismatch rejection')
