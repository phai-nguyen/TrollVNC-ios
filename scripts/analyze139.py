#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Join one V10.39 server session and one v0.3.40 Receiver session.
Use local elapsed times only. No image, host address or touch coordinate is read.
A missing sample is never replaced with a later sample.
"""
import argparse
import csv
import re
import statistics
import sys
from collections import defaultdict


def records(lines, version):
    for line in lines:
        if version+' RFB50 ' not in line:
            continue
        row=dict(re.findall(r'(\w+)=(\S+)',line))
        if row.get('phase') not in ('move139','show139','motion139','echo139'):
            continue
        for k,v in row.items():
            if k not in ('phase','size','client'):
                row[k]=int(v)
                if row[k]<0 and not (k in ('changeUs','qp') and row[k]==-1):
                    raise ValueError('negative timing or identifier')
        yield row


def check(ok,why):
    if not ok:
        raise ValueError(why)


def join(server,receiver,client=None,sv='V10.39',rv='v0.3.40', input_only=False):
    srv=list(records(server,sv))
    rx=list(records(receiver,rv))
    ids={v['client'] for v in srv}
    if not client and len(ids)!=1:
        raise ValueError('need exactly one client, use --client from '+','.join(sorted(ids)))
    who=client or next(iter(ids))
    check(who in ids or (input_only and client),'unknown client')
    # A Receiver export may contain several connections. Never join across a close.
    sends={}; echoes={}; moves={}; shown={}; live=set()
    for x in srv+rx:
        phase=x['phase']
        if x.get('client',who)!=who:
            continue
        if phase=='echo139':
            check(x['seq'] not in echoes,'duplicate ACK')
            echoes[x['seq']]=x
            continue
        key=x['move']
        check(0<x['down']<key and re.fullmatch(r'[1-9]\d{0,3}x[1-9]\d{0,3}',x['size']),'input identity')
        if phase=='move139':
            check(key not in moves and x['idleUs']>=250000,'duplicate or non-idle input')
            moves[key]=x
        elif phase=='show139':
            slot=(key,x['seq'])
            check(slot not in shown and x['submitted'] in (0,1) and -1<=x['qp']<=51,'duplicate or invalid receiver frame')
            shown[slot]=x
        else:
            slot=(key,x['pos'])
            check(1<=x['pos']<=8 and slot not in sends and x['seq'] not in live,'duplicate or invalid server frame')
            live.add(x['seq'])
            sends[slot]=x
    rows=[]; missing=[]
    for key,d in sorted(moves.items()):
        previous=None
        for pos in range(1,9):
            a=sends.get((key,pos))
            z=shown.get((key,a['seq'])) if a else None
            if not a or not z or not z['submitted']:
                reason='no sender sample' if not a else ('no matching submit' if not z else 'not submitted')
                missing.append((key,pos,reason))
                previous=None
                continue
            check(all(a[k]==z[k] for k in ('frame','seq','bytes','size','down','move')) and
                  all(d[k]==z[k] for k in ('down','move','size')),'mismatched image or gesture')
            check(a['seq'] and a['bytes'] and a['idr'] in (0,1) and a['deferred'] in (0,1),'invalid sample')
            check(0<=a['dispatchUs']<=a['captureUs']<=a['wireUs'] and
                  (a['changeUs']==-1 or a['dispatchUs']<=a['changeUs']<=a['captureUs']),'invalid capture stages')
            check(z['headerUs']<=z['showUs'] and z['bodyUs']<=z['showUs']-z['headerUs']+3,'invalid receiver stages')
            # Header interval = input transit + remote work + return to header.
            # The ACK measures return to header + Receiver hold + ACK path.
            # Use a conservative quantization allowance, not symmetry or clock sync.
            leftover=z['headerUs']-a['wireUs']
            check(leftover>=-4,'impossible cross-device interval')
            upper=max(0,leftover+4)
            echo=echoes.get(a['seq'])
            lower=ack=''
            if echo:
                check(echo['bytes']==a['bytes'] and echo['roundUs']>=echo['holdUs']>0,'invalid ACK')
                ack=echo['roundUs']-echo['holdUs']
                lower=max(0,leftover-ack-4)
            repl=unchanged=gap=''
            if previous:
                x,y=previous
                check(a['seq']==x['seq']+1 and a['frame']==x['frame']+1,'discontinuity')
                repl=a['replaced']-x['replaced']
                unchanged=a['unchanged']-x['unchanged']
                gap=z['showUs']-y['showUs']
                check(min(repl,unchanged,gap)>=0,'out-of-order counters')
            previous=(a,z)
            rows.append(dict(move=key,size=a['size'],pos=pos,seq=a['seq'],deferred=a['deferred'],
                idleUs=d['idleUs'],touchToMoveUs=d['downMoveUs'],queueUs=d['queueUs'],
                inputWriteUs=d['writeUs'],inputMinUs=lower,inputMaxUs=upper,echoNetUs=ack,
                dispatchUs=a['dispatchUs'],firstChangedUs=a['changeUs'],captureUs=a['captureUs'],
                captureToWireUs=a['wireUs']-a['captureUs'],encodeUs=a['encodeUs'],
                writeUs=a['writeUs'],holdUs=a['holdUs'],bodyUs=z['bodyUs'],decodeUs=z['decodeUs'],
                moveToSubmitUs=d['queueUs']+z['showUs'],submitStepUs=gap,
                replaced=repl,unchanged=unchanged,bytes=a['bytes'],idr=a['idr'],firstSliceQP=z['qp']))
    check(rows or (input_only and moves),'no valid pairs; check versions, session and idle threshold')
    return rows,missing


def session(lines,which,rv='v0.3.40'):
    groups=[]; part=[]
    for line in lines:
        if rv+' RFB50 phase=transport ' in line:
            part=[]
        if rv+' RFB50 ' in line:
            part.append(line)
        if ' RFB ended ' in line:
            if part: groups.append(part)
            part=[]
    check(groups and -len(groups)<=which<len(groups),'need completed Receiver session')
    return groups[which]


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('server');ap.add_argument('receiver')
    ap.add_argument('--client');ap.add_argument('--session',type=int,default=-1,help='Receiver session, -1 is last closed v0.3.40 session')
    ap.add_argument('--csv')
    args=ap.parse_args()
    with open(args.server,encoding='utf8',errors='replace') as a,open(args.receiver,encoding='utf8',errors='replace') as b:
        rows,miss=join(a,session(b,args.session),args.client)
    print('Matched frames',len(rows),'unavailable slots',len(miss))
    for key,pos,reason in miss:
        print('incomplete',key,pos,reason)
    groups=defaultdict(list)
    for row in rows:
        groups[row['size'],row['deferred'],row['pos']].append(row)
    for k,g in sorted(groups.items()):
        def med(field):
            vals=[v[field] for v in g if v[field] not in ('',-1)]
            return statistics.median(vals) if vals else 'n/a'
        print('size, deferred, position',k,'n',len(g),'medians',
              {field:med(field) for field in ('moveToSubmitUs','submitStepUs','firstChangedUs','holdUs','firstSliceQP','bytes')})
    if args.csv:
        with open(args.csv,'x',encoding='utf8',newline='') as f:
            w=csv.DictWriter(f,fieldnames=rows[0])
            w.writeheader();w.writerows(rows)


if __name__=='__main__':
    try: main()
    except (KeyError,ValueError,OSError) as err:
        sys.exit('Invalid or incomplete data: '+str(err))
