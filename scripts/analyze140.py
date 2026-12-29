#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""V10.40 + v0.3.41. Report all matched idle trials and flag actual exposure."""
import argparse
import csv
import math
import re
import statistics
import sys
import analyze139 as trace

SV, RV = 'V10.40', 'v0.3.41'
UNKNOWN = 4294967295

def events(lines,version,phase):
    for line in lines:
        if version+' RFB50 ' not in line or 'phase='+phase+' ' not in line:
            continue
        row=dict(re.findall(r'(\w+)=(\S+)',line))
        if row.get('phase')!=phase:
            continue
        for k in row:
            if k not in ('phase','client','size'):
                row[k]=int(row[k])
                trace.check(row[k]>=0,'negative field')
        yield row

def bydown(rows):
    answer={}
    for row in rows:
        n=row['down']
        trace.check(n>0 and n not in answer,'duplicate contact')
        answer[n]=row
    return answer

def lifts(lines):
    # Existing A14 gesture record, paired by ID. Do not match by wall time.
    result={}
    for line in lines:
        if RV+' RFB50 phase=gesture ' not in line or ' event=up ' not in line:
            continue
        values=dict(re.findall(r'(\w+)=(\S+)',line))
        g=int(values['gesture'])
        span=values.get('inputSpanMs','')
        if g==0 or not re.fullmatch(r'[0-9]+[.,][0-9]{3}',span):
            continue
        trace.check(g not in result,'duplicate release')
        result[g]=int(span.replace('.','').replace(',',''))
    return result

def coherence(us):
    # Descriptive only. Circular phase concentration, independent of clock origin.
    if len(us)<2: return None
    phases=[math.tau*(x%307200)/307200 for x in us]
    return round(math.hypot(sum(map(math.cos,phases)),sum(map(math.sin,phases)))/len(us),3)

def analyze(server,rx,who=None,sv=SV):
    trace.check(sv in (SV,"V10.41","V10.42","V10.43"),"unexpected server")
    ids={r['client'] for r in events(server,sv,'offer140') if r['enabled']==1}
    if who is None:
        trace.check(len(ids)==1,'specify --client from '+', '.join(sorted(ids)))
        who=next(iter(ids))
    trace.check(who in ids,'no active offer140')
    def local(phase):
        return [r for r in events(server,sv,phase) if r['client']==who]
    screen=local('closed140')
    receiver=list(events(rx,RV,'closed140'))
    trace.check(len(receiver)==len(screen)==1,'need one closed session on both phones')
    end=screen[0]
    renewal=sv=='V10.43'
    limit=1800
    if renewal:
        trace.check(any(o['enabled'] and o['renewOnDown']==1 and o['capMs']==12000
                        for o in local('offer140')),'missing renewal policy')
        limit=min((1+end['renewals'])*1800,1+end['elapsedMs']//50)
        trace.check(end['trials']<=end['renewals'] and end['tailSent']<=end['sent']<=end['attempts'],
                    'inconsistent window totals')
    trace.check(receiver[0]['offered']==1 and receiver[0]['seen']<=end['sent']<=limit,'pulse totals impossible')
    touch=bydown(local('idle140'))
    moves=bydown(events(rx,RV,'move139'))
    releases=lifts(rx)
    gesture_ids=[v['gesture140'] for v in moves.values()]
    trace.check(all(gesture_ids) and len(set(gesture_ids))==len(gesture_ids),'invalid gesture reference')
    input_only=renewal and any(n in touch and touch[n]['move']==e['move'] for n,e in moves.items())
    pairs,missing=trace.join(server,rx,who,sv,RV,input_only=input_only)
    downs={}
    if renewal:
        for line in rx:
            if RV+' RFB50 phase=gesture ' not in line or ' event=down ' not in line:continue
            e=dict(re.findall(r'(\w+)=(\S+)',line))
            g=int(e['gesture'])
            trace.check(g not in downs,'duplicate down')
            downs[g]=int(e['frame'])
    pairs_by_move={}
    for row in pairs:
        pairs_by_move.setdefault(row['move'],{})[row['pos']]=row
    prior=total=0
    for n,item in sorted(touch.items()):
        ix=item['trial']
        trace.check(prior<ix<=end['trials'] and item['arm']==(1 if sv in ('V10.41','V10.42','V10.43') else int((ix-1)%4 in (1,2))),'invalid trial order or arm')
        if renewal:
            trace.check(item['idleUs']<=item['wireIdleUs'] and item['wasLive'] in (0,1) and
                        (not item['move'] or (n<item['move'] and item['rxMoveUs']<=item['spanUs'])) and
                        (not item['up'] or item['up']>max(n,item['move'])),'invalid touch timing')
        trace.check((renewal or 250000<=item['idleUs']<8000000) and item['sent']<=end['sent'] and
                    total<=item['sent']-item['pulses'] and (item['arm'] or not item['pulses']),'invalid pulse history')
        prior,total=ix,item['sent']
    trials=[]
    for down,evt in sorted(moves.items()):
        m=evt['move']
        t=touch.get(down)
        slots=pairs_by_move.get(m,{})
        first=slots.get(1,{})
        row=dict(down=down,move=m,size=evt['size'],idleUs=evt['idleUs'],trial='',arm='',confirmed='',
                 inside=int(1000000<=evt['idleUs']<=6500000),matched=len(slots),reason='')
        for k in ('seen140','age140Us','queueUs','writeUs','downMoveUs','gesture140','txDownUs'):
            row[k]=evt[k]
        for k in ('inputMinUs','inputMaxUs','moveToSubmitUs','dispatchUs','firstChangedUs','captureToWireUs','encodeUs','decodeUs','idr','bytes'):
            row[k]=first.get(k,'')
        span=releases.get(evt['gesture140'],'')
        trace.check(span=='' or span+2>=evt['downMoveUs'],'release before motion')
        row['heldUs']=span
        row['afterLiftUs']='' if span=='' or not first else evt['downMoveUs']+first['moveToSubmitUs']-span
        for i in range(1,9):
            row['qp'+str(i)]=slots.get(i,{}).get('firstSliceQP','')
        row['steps']=sum(x['submitStepUs']!='' for x in slots.values())
        row['over25']=sum(x['submitStepUs']!='' and x['submitStepUs']>25000 for x in slots.values())
        row['late100']='' if not first or first['inputMinUs']=='' else int(first['inputMinUs']>=100000)
        if t:
            trace.check(t['move']==m,'motion mismatch')
            row.update(trial=t['trial'],arm='B' if t['arm'] else 'A')
            seen=evt['seen140']
            trace.check(seen<=receiver[0]['seen'] and seen<=t['sent'],'receiver count ahead of server')
            recent=(0<=evt['age140Us']<=150000 and evt['age140Us']<evt['idleUs'])
            observed=recent and t['sent']-t['pulses']<seen<=t['sent']
            row['confirmed']=int(observed if t['arm'] else not recent)
            for k in ('rxDownUs','pulses','sent','lastUs','skip','downWaitUs','downReadyUs','downTypeUs','downBodyUs',
                      'moveWaitUs','moveReadyUs','moveTypeUs','moveBodyUs'):
                row[k]='' if t[k]==UNKNOWN else t[k]
        if renewal:
            g=evt['gesture140']
            received=downs[g+1]-downs[g] if g in downs and g+1 in downs else ''
            trace.check(received=='' or received>=0,'frame count regressed')
            row.update(receivedBeforeNextDown=received,
                idleBand='under8' if evt['idleUs']<8000000 else ('8to12' if evt['idleUs']<12000000 else '12plus'),
                past1800=int(evt['seen140']>=1800),past240s=int(evt['txDownUs']>=240000000))
            for k in ('up','wireIdleUs','rxMoveUs','wasLive'):
                row[k]='' if not t or t[k]==UNKNOWN else t[k]
        flags=[]
        if not t: flags.append('unassigned')
        if not row['inside']: flags.append('outside')
        if span=='': flags.append('no-lift')
        if not first: flags.append('no-first')
        elif row['late100']=='': flags.append('no-echo')
        if t and not row['confirmed']: flags.append('unconfirmed')
        if len(slots)<8: flags.append('incomplete')
        row['reason']='|'.join(flags)
        trials.append(row)
    result=dict(client=who,assigned=end['trials'],logged=len(touch),
        trials_without_rx=len(set(touch)-set(moves)),rx_moves=len(moves),
        missing_positions=len(missing),sent=end['sent'],seen=receiver[0]['seen'],errors=end['errors'])

    if renewal:
        result.update({k:end[k] for k in ('attempts','tailSent','renewals','elapsedMs')})
        result['noFrameBeforeNextDown']=sum(r['receivedBeforeNextDown']==0 for r in trials)
        result['missingNextDown']=sum(r['receivedBeforeNextDown']=='' for r in trials)
    return trials,pairs,result

def summarize(rows):
    # Keep assigned failures in the primary comparison. The confirmed-only
    # subset can be biased towards a naturally responsive connection.
    for size in sorted({r['size'] for r in rows}):
        for arm in ('A','B'):
            g=[x for x in rows if x['size']==size and x['arm']==arm and x['inside']]
            if not g: continue
            def med(k):
                vals=[x[k] for x in g if x[k] not in ('',-1)]
                return round(statistics.median(vals)/1000,3) if vals else None
            print(size,arm,'n',len(g),'confirmed',sum(x['confirmed'] for x in g),
                  'after lift',sum(x['afterLiftUs']!='' and x['afterLiftUs']>0 for x in g),
                  'of',sum(x['afterLiftUs']!='' for x in g),
                  'R307 (tx,rx)',tuple(coherence([x[k] for x in g if x[k]!='']) for k in ('txDownUs','rxDownUs')),
                  'missing first',sum(x['moveToSubmitUs']=='' for x in g),
                  'lower bound >=100ms',sum(x['late100']==1 for x in g),'of',sum(x['late100']!='' for x in g),
                  'medians (ms)',{k[:-2]:med(k) for k in ('moveToSubmitUs','inputMinUs','inputMaxUs',
                      'moveReadyUs','moveTypeUs','moveBodyUs','firstChangedUs','encodeUs')},
                  'steps >25ms',sum(x['over25'] for x in g),'of',sum(x['steps'] for x in g))

def save(rows,name):
    if not name: return
    keys=list(dict.fromkeys(k for row in rows for k in row))
    with open(name,'x',newline='',encoding='utf-8-sig') as f:
        writer=csv.DictWriter(f,fieldnames=keys)
        writer.writeheader()
        writer.writerows(rows)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('server');p.add_argument('receiver')
    p.add_argument('--client');p.add_argument('--session',type=int,default=-1)
    p.add_argument('--csv');p.add_argument('--frames')
    a=p.parse_args()
    try:
        with open(a.server,errors='replace',encoding='utf8') as s,open(a.receiver,errors='replace',encoding='utf8') as r:
            result,frames,meta=analyze(list(s),trace.session(r,a.session,RV),a.client)
        print(meta)
        summarize(result)
        save(result,a.csv);save(frames,a.frames)
    except (ValueError,KeyError,OSError) as error:
        sys.exit('Invalid or incomplete trial: '+str(error))
