#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate a complete V10.37 through V10.42 timing log, export sender timings in us, and
optionally join periodic receiver samples (submit bounds in ms)."""
import argparse
import csv
import math
import re
import runpy
import sys
from pathlib import Path

FIELDS = ('seq flags readyUs publishWaitUs reserveUs wireUs encodeUs submitUs '
          'finishUs tailUs writeUs gapUs holdUs ticks unchanged replaced').split()


def is_trace(line):
    return 'V10.42 RFB50 client=' in line or 'V10.41 RFB50 client=' in line or 'V10.40 RFB50 client=' in line or 'V10.39 RFB50 client=' in line or 'V10.37 RFB50 client=' in line or 'V10.38 RFB50 client=' in line


def read(lines, client=None):
    version,mode,prev_early=None,None,(0,0)
    rows, seen, final, previous = [], set(), None, None
    for line in lines:
        if not is_trace(line):
            continue
        x = dict(re.findall(r'(\w+)=(\S+)', line))
        if x.get('phase') not in ('timing137', 'handoff136'):
            continue
        if client is None:
            client = x['client']
        if x['client'] != client:
            continue
        ver = 42 if "V10.42 RFB50 client=" in line else 41 if "V10.41 RFB50 client=" in line else 40 if "V10.40 RFB50 client=" in line else 39 if "V10.39 RFB50 client=" in line else 38 if 'V10.38 RFB50 client=' in line else 37
        if version is not None and version != ver:
            raise ValueError('mixed versions')
        version = ver
        if final is not None:
            raise ValueError('multiple sessions or data after final record')
        if x['phase'] == 'handoff136':
            counts = [int(x[k]) for k in ('samplesTotal','movedTotal','writtenTotal','over33Total')]
            n, moved, written, old = counts
            if (x['limitMs'] != '19' or x['enabled'] not in ('0','1') or
                    not 0 <= float(x['maxAgeMs']) <= 19 or int(x['olderTotal']) or
                    not 0 <= written <= min(moved,n) or not 0 <= old <= n or
                    (x['enabled']=='0' and moved) or
                    (previous and (x['enabled']!=previous[0] or
                                   any(a<b for a,b in zip(counts,previous[1]))))):
                raise ValueError('bad handoff counters, order or age')
            if version>=38:
                m, em, ew = (int(x[k]) for k in ('earlyMode','earlyMoved','earlyWritten'))
                if (not 0<=m<=int(x['enabled']) or (mode is not None and m!=mode)
                        or not 0<=ew<=em<=m*moved or ew>written or written-ew>moved-em
                        or em<prev_early[0] or ew<prev_early[1]):
                    raise ValueError('invalid early counters')
                mode,prev_early=m,(em,ew)
            previous = x['enabled'],counts
            if x['final']=='1':
                final = x
            continue
        entries = x['us'].split('|')
        if len(entries) != int(x['n']):
            raise ValueError('truncated batch')
        for entry in entries:
            fields = list(map(int,entry.split(',')))
            if len(fields)!=len(FIELDS) or min(fields)<0 or max(fields)>4294967295:
                raise ValueError('invalid timing row')
            row = dict(zip(FIELDS,fields))
            seq, f = row['seq'],row['flags']
            if seq in seen or not 0<=f<(2048 if version>=38 else 1024) or (f&1536 and not f&1):
                raise ValueError('ambiguous sequence or unknown flags')
            seen.add(seq)
            if (row['readyUs'] + row['publishWaitUs'] > row['reserveUs'] or
                    row['reserveUs'] > row['wireUs'] or
                    (not f&32 and any(row[k] for k in ('ticks','unchanged','replaced')))):
                raise ValueError('invalid stages or gap across reset')
            for k,bit in [('wireUs',16), ('gapUs',256)]:
                if row[k]!=33000 and (row[k]>33000)!=bool(f&bit):
                    raise ValueError('threshold mismatch')
            age = row['readyUs'] + row['publishWaitUs']  # both intervals floor to us
            if f&1 and (age>19000 or (age>18000 and not f&512) or (age<17999 and f&512)):
                raise ValueError('invalid handoff age')
            row['path'] = 'handoff' if f&1 else 'normal'
            rows.append(row)
    if not rows or not final:
        raise ValueError('need complete measurements and handoff136 final=1')
    actual = [len(rows),sum(r['flags']&1 for r in rows),sum(bool(r['flags']&16) for r in rows)]
    if actual != [int(final[k]) for k in ('samplesTotal','writtenTotal','over33Total')]:
        raise ValueError('timing137 and handoff136 totals disagree')
    if sum(bool(r['flags']&1024) for r in rows)!=prev_early[1]:
        raise ValueError('early write mismatch')
    # Compare nearest-rank wire p95 with the old 1 ms ceiling histogram.
    w = percentile([r['wireUs'] for r in rows])
    if not min(101,(w+999)//1000) <= int(final['capWireP95Ms']) <= min(101,w//1000+1):
        raise ValueError('p95 histogram mismatch')
    return rows,final


def percentile(values):
    return sorted(values)[math.ceil(len(values)*0.95)-1]


def join(rows, server, receiver, client):
    helper = runpy.run_path(str(Path(__file__).with_name('measure-submit.py')))
    s = helper['read'](server,client)
    r = helper['read'](receiver)
    matched = {int(seq):(low,high) for seq,start,low,high in helper['bounds'](s,r)
               if start=='capture' and int(seq)%120==0}
    n=0
    for row in rows:
        seq=row['seq']
        if seq not in matched:
            continue
        # Reject accidental joins to another run or a different front image.
        stamp=s['framePath'][str(seq)]
        if (abs(float(stamp['capToWireMs'])*1000-row['wireUs'])>1.1 or
                abs(float(stamp['capToReserveMs'])*1000-row['reserveUs'])>1.1):
            raise ValueError('mismatched capture stamps')
        row['minSubmitMs'],row['maxSubmitMs']=matched[seq]
        n+=1
    if not n:
        raise ValueError('no unambiguous periodic samples matched the Receiver log')
    return n


def transitions(rows):
    for old,cur in zip(rows,rows[1:]):
        if (cur['flags']&32) and cur['seq']==((old['seq']+1)&0xffffffff):
            yield old,cur


def describe(rows):
    pairs=list(transitions(rows))
    for name,bit in (('regular',0),('render',1),('dirty check',1025)):
        follow=[cur for prev,cur in pairs if (prev['flags']&1025)==bit]
        if follow:
            print('after',name,'n',len(follow),'replaced',sum(v['replaced'] for v in follow),
                  'next gap P95 us',percentile([v['gapUs'] for v in follow]))
    print('All adjacent pairs',len(pairs),'replaced',sum(v['replaced'] for _,v in pairs),
          'gaps >=25001us',sum(v['gapUs']>25000 for _,v in pairs))
    for label in ('normal','handoff'):
        group=[r for r in rows if r['path']==label]
        clean=[r for r in group if r['flags']&2 and r['flags']&64 and not r['flags']&12]
        print(label,'n',len(group),'wire>33ms',sum(bool(r['flags']&16) for r in group))
        for name,subset in [('all',group),('direct C without retries or IDR',clean)]:
            if not subset:
                continue
            fields=['wireUs'] if name=='all' else FIELDS[2:11]+['holdUs']
            print(' ',name,len(subset),'p95 (us)', {k:percentile([r[k] for r in subset]) for k in fields})
        if label=='handoff':
            for late in (False,True):
                subset=[r for r in group if bool(r['flags']&512)==late]
                print('  swap age', '(18,19] ms' if late else '<=18 ms',
                      'n',len(subset),'wire>33ms',sum(bool(r['flags']&16) for r in subset))
        paired=[r for r in group if 'minSubmitMs' in r]
        if paired:
            print('  periodic submit bounds (ms), n',len(paired),
                  'p95' if len(paired)>=20 else 'too few for p95',
                  [percentile([r[k] for r in paired]) for k in ('minSubmitMs','maxSubmitMs')]
                  if len(paired)>=20 else '')
    gaps=[r for r in rows if r['flags']&32 and r['flags']&256]
    print('Adjacent send gaps >33 ms',len(gaps),'including unchanged ticks',
          sum(r['unchanged']>0 for r in gaps),'with replacements',sum(r['replaced']>0 for r in gaps))


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('server')
    ap.add_argument('--client')
    ap.add_argument('--receiver')
    ap.add_argument('--csv')
    args=ap.parse_args()
    with open(args.server,encoding='utf-8',errors='replace') as f:
        lines=[line for line in f if is_trace(line) and
               ('phase=timing137 ' in line or 'phase=handoff136 ' in line)]
    ids={re.search(r'client=(\S+)',line)[1] for line in lines}
    if len(ids)>1 and not args.client:
        raise ValueError('choose --client from '+', '.join(sorted(ids)))
    rows,last=read(lines,args.client)
    if args.receiver:
        join(rows,args.server,args.receiver,last['client'])
    print('client',last['client'],'enabled',last['enabled'],'n',len(rows),
          'moved',last['movedTotal'],'matched',last['writtenTotal'])
    if 'earlyMode' in last:
        print('earlyMode',last['earlyMode'],'earlyMoved',last['earlyMoved'],'earlyWritten',last['earlyWritten'])
    describe(rows)
    if args.csv:
        with open(args.csv,'w',encoding='utf-8',newline='') as out:
            w=csv.DictWriter(out,fieldnames=FIELDS+['path','minSubmitMs','maxSubmitMs'])
            w.writeheader()
            w.writerows(rows)


if __name__ == '__main__':
    try:
        main()
    except (ValueError,KeyError,OSError) as exc:
        sys.exit('Invalid data: '+str(exc))
