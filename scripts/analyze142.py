#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read V10.42/V10.43 onset and discard timings on the sender clock, one client at a time."""
import argparse
import csv
import re
from pathlib import Path
from analyze137 import read

SV=re.compile(r'V10\.(42|43) RFB50 client=(\S+)')

def check(ok,msg):
    if not ok:
        raise ValueError(msg)

def analyze(lines, client=None):
    groups={}
    versions={}
    for line in lines:
        m=SV.search(line)
        if not m:continue
        version,who=m.groups()
        versions.setdefault(who,set()).add(version)
        groups.setdefault(who,[]).append(line)
    if client is None:
        check(len(groups)==1,'select one V10.42/V10.43 client with --client')
        client=next(iter(groups))
    check(client in groups,'unknown V10.42/V10.43 client')
    check(len(versions[client])==1,'mixed versions')
    session=groups[client]
    motion,starts,losses={},{},{}
    for line in session:
        phase=re.search(r'\bphase=(motion139|onset142|probe142)\b',line)
        if not phase: continue
        tag=phase[1]
        r={k:int(v) for k,v in re.findall(r'\b(\w+)=(-?\d+)\b',line) if k not in ('client','size')}
        if tag=='motion139' and r['pos']!=1:continue
        if tag!='motion139':check(r['matched'] in (0,1),'bad match flag')
        table={'motion139':motion,'onset142':starts,'probe142':losses}[tag]
        key=(r['p'],r['q']) if tag=='probe142' else (r['move'],r['seq'])
        check(key not in table,'duplicate sample')
        table[key]=r
    ticks=[]
    for key,r in starts.items():
        check(key in motion,'missing motion139')
        if not r['matched']:continue
        m=motion[key]
        span=r['firstDelayNs']+r['remainingNs']
        check(0<=m['dispatchUs']<=m['changeUs']<=m['captureUs'] and
              min(r['firstDelayNs'],r['remainingNs'],r['longestNs'],r['checkNs'])>=0 and
              1<=r['ticks']<32 and r['longestNs']<=r['remainingNs'] and
              abs(span-(m['changeUs']-m['dispatchUs'])*1000)<=1000,'inconsistent onset')
        ticks.append(dict(move=key[0],seq=key[1],ticks=r['ticks'],firstDelayNs=r['firstDelayNs'],
            remainingNs=r['remainingNs'],longestNs=r['longestNs'],checkNs=r['checkNs'],
            dispatchUs=m['dispatchUs'],changeUs=m['changeUs']))
    # A portrait-only session can have starts without any landscape trace.
    targets={}
    if losses or any('phase=timing137 ' in line for line in session):
        frames,_=read(session,client)
        targets={(p['seq'],q['seq']):q['replaced'] for p,q in zip(frames,frames[1:])
                 if q['flags']&32 and q['seq']==p['seq']+1 and q['replaced']}
    opportunities=[]
    for key,r in losses.items():
        check(targets.get(key)==r['lost'],'inconsistent replacement count')
        if not r['matched']:continue
        check(r['lost']==1 and 0<=r['readyNs']<=r['tickNs']<=r['discardNs'] and
              r['packNs']<=r['writeEndNs']<=r['releaseNs'],'invalid discard interval')
        for delay in (80,350):
            # The time test is optimistic. It grants no ACK or swap permission.
            def room(stage):
                return min(19000000,r['discardNs'])-max(r['tickNs'],r[stage])-delay*1000
            pack,write,release=map(room,('packNs','writeEndNs','releaseNs'))
            opportunities.append(dict(p=key[0],q=key[1],delayUs=delay,packRoomNs=pack,
                writeRoomNs=write,unlockRoomNs=release,onlyPack=int(pack>=0>release),
                onlyWrite=int(write>=0>release)))
    check(motion or targets or starts,'no onset or discard data')
    return ticks,opportunities,dict(firstFrames=len(motion),matchedStarts=len(ticks),
        replaced=sum(targets.values()),matchedDiscards=len(opportunities)//2)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('server',type=Path)
    p.add_argument('--client')
    p.add_argument('--ticks',type=Path)
    p.add_argument('--discards',type=Path)
    args=p.parse_args()
    with args.server.open(errors='replace') as f:
        t,d,stats=analyze(f,args.client)
    print(stats)
    for dest,rows in [(args.ticks,t),(args.discards,d)]:
        if dest and rows:
            with dest.open('w',newline='') as f:
                writer=csv.DictWriter(f,rows[0].keys())
                writer.writeheader()
                writer.writerows(rows)
    if not t and not d:
        raise SystemExit('No matched probes. Do not infer zero opportunity.')
