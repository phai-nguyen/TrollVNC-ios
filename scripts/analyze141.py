#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""V10.41 through V10.43 + Receiver v0.3.41. ABBA periodic-key experiment."""
import argparse
from statistics import median
from collections import defaultdict
import sys
import analyze140 as idle
from analyze139 import check,session,records

SV='V10.41'
def med(values):
    vals=[v for v in values if v not in ('',-1)]
    return median(vals) if vals else ''

def extend(rows,frames,rx,shots=None):
    """Anchor on real positions 1..8 and require a contiguous A14 extension.
    Never guess a later position from elapsed time or accept a different gesture.
    """
    seen={(z['move'],z['seq']):z for z in records(rx,idle.RV) if z['phase']=='show139'}
    bymove=defaultdict(dict)
    for f in frames: bymove[f['move']][f['pos']]=f
    for row in rows:
        move=row['move']
        data=bymove[move]
        start=data.get(1)
        last=None
        extension=[]
        for j in range(1,13):
            if not start or (j<=8 and j not in data):break
            seq=start['seq']+j-1
            z=seen.get((move,seq))
            if not z or not z['submitted']:break
            check(z['frame']==seen[move,start['seq']]['frame']+j-1 and z['down']==row['down'] and
                  z['size']==row['size'] and z['bytes']>0 and z['headerUs']<=z['showUs'] and
                  (last is None or z['showUs']>=last),'invalid extension')
            gap=z['showUs']-last if last is not None else ''
            last=z['showUs']
            if j>8:extension.append((z['qp'],gap))
            if shots is not None and row['aligned']:
                e=shots.get(row['quality'],{}).get(j)
                if e:
                    check(all(e[k]==z[k] for k in ('frame','seq','bytes','move')),'tail mismatch')
                    e.update(rxQP=z['qp'],rxStepUs=gap,rxSubmitUs=z['showUs']+row['queueUs'])
        row['nExtra']=len(extension)
        for i in range(4):
            row['qp'+str(9+i)],row['step'+str(9+i)+'Us']=extension[i] if len(extension)>i else ('','')
        row['maxStep9to12Us']=max(gap for _,gap in extension) if len(extension)==4 else ''
        row['qp9to12']=med([v for v,_ in extension]) if len(extension)==4 and all(q>=0 for q,_ in extension) else ''

def analyze(server,rx,client=None,sv=SV):
    rows,frames,meta=idle.analyze(server,rx,client,sv)
    def local(phase):
        return [v for v in idle.events(server,sv,phase) if v['client']==meta['client']]
    shots=defaultdict(dict)
    latest=0
    for event in sorted(local('key141'),key=lambda v:v['frame']):
        tid=event['quality']
        pos=event['pos']
        check(event['frame']>latest and event['seq']>0 and event['bytes']>0,'invalid writer order')
        latest=event['frame']
        check(tid>0 and 1<=pos<=16 and pos not in shots[tid],'bad key sample')
        check(all(event[k] in (0,1) for k in ('due','force','defer','pay','idr')),'invalid flags')
        check(not event['force'] or event['idr'],'forced frame lacks IDR')
        check(not event['pay'] or event['force'],'unpaid IDR')
        check(not event['defer'] or (not event['force'] and tid%4 in (2,3) and pos<=8),'invalid defer')
        prev=shots[tid].get(pos-1)
        if prev:
            check(event['move']==prev['move'] and event['frame']==prev['frame']+1 and
                  event['seq']==prev['seq']+1,'nonconsecutive key frames')
        shots[tid][pos]=event
    touches=idle.bydown(local('idle140'))
    last=0
    for down,event in sorted(touches.items()):
        q=event['quality']
        if q:
            check(last<q<=event['trial'] and event['move']>down and
                  1000000<=event['idleUs']<=7000000,'bad quality assignment')
            last=q
    grouped=defaultdict(dict)
    for f in frames:grouped[f['move']][f['pos']]=f
    linked=set()
    for r in rows:
        t=touches.get(r['down'],{})
        q=t.get('quality',0)
        # The heartbeat is active for both arms. Keep pulse confirmation separate.
        r['pulseArm']=r.pop('arm')
        r['quality']=q or ''
        r['arm']=('B' if q%4 in (2,3) else 'A') if q else ''
        r['pathL1Px']=t.get('travelPx','')
        r['serverSpanUs']=t.get('spanUs','')
        seq=shots.get(q,{})
        if q:linked.add(q)
        check(all(e['move']==r['move'] for e in seq.values()),'wrong gesture')
        samples=grouped[r['move']]
        first=seq.get(1,{})
        aligned=bool(first and 1 in samples and first['seq']==samples[1]['seq'])
        if aligned:
            for i in set(samples).intersection(seq):
                check(all(samples[i][k]==seq[i][k] for k in ('seq','bytes','idr')),'frame mismatch')
        r['primary']=int(bool(q and r['inside']))
        r['aligned']=int(aligned)
        r['dueFirst']=first.get('due','')
        r['forceFirst']=first.get('force','')
        r['deferredFirst']=first.get('defer','')
        r['autoIDRFirst']=int(first['idr'] and not first['force']) if first else ''
        r['firstIDRPos']=min((i for i,e in seq.items() if e['idr']),default='')
        r['payPos']=min((i for i,e in seq.items() if e['pay']),default='')
        r['nKey']=len(seq)
        r['nTail']=sum(k>8 for k in seq)
        r['maxTailBytes']=max((e['bytes'] for i,e in seq.items() if i>8),default='')
        r['maxTailWireGapUs']=max((e['gapUs'] for i,e in seq.items() if i>8),default='')
        r['tailOver25']=sum(i>8 and e['gapUs']>25000 for i,e in seq.items())
        r['maxTailEncodeUs']=max((e['encUs'] for i,e in seq.items() if i>8),default='')
        r['bytes8']=sum(e['bytes'] for e in samples.values()) if len(samples)==8 else ''
        r['firstPct']=round(100*r['bytes']/r['bytes8'],2) if r['bytes8'] else ''
        r['lateQP']=med([r['qp6'],r['qp7'],r['qp8']]) if all(r['qp'+str(i)] not in ('',-1) for i in (6,7,8)) else ''
        r['issues']='|'.join(a for a,b in [('no-assignment',not q),('no-key-log',not first),
            ('unaligned',first and not aligned),('not-due',first and not first['due']),
            ('short-tail',r['nTail']<8),('missing-QP',r['lateQP']=='')] if b)
    extend(rows,frames,rx,shots)
    meta.update(unlinked_quality_logs=len(set(shots)-linked),quality_moves=len(linked),writer_frames=sum(map(len,shots.values())))
    return rows,frames,meta,[e for q in sorted(shots) for _,e in sorted(shots[q].items())]

def report(rows):
    if rows and 'idleBand' in rows[0]:
        for band,after in sorted({(r['idleBand'],r['past1800']) for r in rows}):
            batch=[r for r in rows if r['idleBand']==band and r['past1800']==after]
            print(band,'seen >=1800',after,'n',len(batch),'confirmed',sum(r['confirmed']==1 for r in batch),
                  'no frame before next down',sum(r['receivedBeforeNextDown']==0 for r in batch),
                  'missing first',sum(r['moveToSubmitUs']=='' for r in batch),
                  'median move to submit (us)',med([r['moveToSubmitUs'] for r in batch]))
    for size in sorted({x['size'] for x in rows}):
        for arm in 'AB':
            group=[r for r in rows if r['primary'] and r['size']==size and r['arm']==arm]
            if not group: continue
            print(size,arm,'assigned',len(group),'pulse confirmed',sum(r['confirmed'] for r in group),
                  'no first',sum(r['moveToSubmitUs']=='' for r in group),'aligned',sum(r['aligned'] for r in group),
                  'due',sum(r['dueFirst']==1 for r in group),'deferred',sum(r['deferredFirst']==1 for r in group),
                  'automatic IDR',sum(r['autoIDRFirst']==1 for r in group),'complete tails',sum(r['nTail']==8 for r in group))
            for k in ['moveToSubmitUs','afterLiftUs','bytes','firstPct','lateQP','qp9to12','maxStep9to12Us','maxTailBytes','maxTailEncodeUs','maxTailWireGapUs']:
                vals=[r[k] for r in group if r[k]!='' and (not k.startswith('maxTail') or r['nTail']==8)]
                print(' ',k,'n',len(vals),'median',med(vals))
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('server');p.add_argument('receiver');p.add_argument('--client')
    p.add_argument('--session',type=int,default=-1)
    p.add_argument('--version',choices=[SV,'V10.42','V10.43'],default=SV)
    for k in ['csv','frames','writer']: p.add_argument('--'+k)
    a=p.parse_args()
    try:
        with open(a.server,encoding='utf8',errors='replace') as s,open(a.receiver,encoding='utf8',errors='replace') as f:
            result,frames,meta,log=analyze(list(s),session(f,a.session,idle.RV),a.client,a.version)
        print(meta);report(result)
        idle.save(result,a.csv);idle.save(frames,a.frames)
        if log:idle.save(log,a.writer)
        elif a.writer:print('No key141 rows, skipping writer CSV',file=sys.stderr)
    except (KeyError,OSError,ValueError) as err:
        sys.exit('Incomplete or invalid pair: '+str(err))
