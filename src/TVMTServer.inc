// SPDX-License-Identifier: GPL-2.0-or-later
// Serialize hand ownership across viewer input threads. Never reuse a point
// from another client or from the previous framebuffer after a rotation.
static TVClientState *tvmtOwner;
static void tvmtRelease(TVClientState *st) {
    STHIDEventGenerator *gen=[STHIDEventGenerator sharedGenerator];
    @synchronized(gen) {
        if (tvmtOwner!=st) return;
        TVMTPhase phases[TVMTCount]={};
        for (int i=0;i<TVMTCount;i++)
            if (st->hand.mask&(1u<<i)) phases[i]=TVMTCancel;
        [gen sendContactPoints:st->handPoints phases:phases];
        st->hand={};
        tvmtOwner=nullptr;
        __atomic_store_n(&st->remoteHeld,0u,__ATOMIC_RELAXED);
    }
}

extern "C" int tvmtReceive(rfbClientPtr cl,const uint8_t packet[TVMTSize]) {
    TVClientState *st=tvGetClientState(cl);
    if (!st || cl->state!=decltype(cl->state)::RFB_NORMAL || !st->lanPasswordOK) return 0;
    TVMTFrame next;
    if (!tvmtRead(packet,&next)) return 0;
    const auto arrived=tv115Now();
    const bool down140=next.mask && !st->contact139.mask;
    TV139Motion event{};
    const bool eligible=!gViewOnly && !cl->viewOnly && !next.cancel &&
        next.width==gWidth && next.height==gHeight && tv114SingleViewer();
    if (next.mask && !st->contact139.mask) {
        const auto last=__atomic_load_n(&st->wire139,__ATOMIC_RELAXED);
        st->armed139=last && arrived>=last && arrived-last>=100*tv139::ms;
        st->inbox139.put({});
    }
    if (!eligible || (next.mask && (next.mask & (next.mask-1)))) st->inbox139.put({});
    if (gViewOnly || cl->viewOnly || next.cancel ||
        next.width!=gWidth || next.height!=gHeight) {
        st->idle140.row={};
        (void)tv139Visit(&st->contact139,&next,false,arrived,false,&event);
        tvmtRelease(st);
        return 1;
    }
    const uint64_t start=tv115Now();
    STHIDEventGenerator *gen=[STHIDEventGenerator sharedGenerator];
    @synchronized(gen) {
        bool changed=false;
        for (int i=0;i<TVMTCount;++i)
            changed |= tvmtPhase(&st->hand,&next,i)==TVMTMove;
        const bool moved=tv139Visit(&st->contact139,&next,changed,arrived,eligible,&event);
        if ((tvmtOwner && tvmtOwner!=st) || st->lastButtonMask ||
            (!tvmtOwner && cl->screen->pointerClient && cl->screen->pointerClient!=cl)) return 1;
        if (!next.mask && !st->hand.mask) return 1;
        if (st->hand.mask && (next.width!=st->hand.width || next.height!=st->hand.height)) {
            tvmtRelease(st);
            return 1;
        }
        TVMTPhase phases[TVMTCount]={};
        for (int i=0;i<TVMTCount;i++) {
            phases[i]=tvmtPhase(&st->hand,&next,i);
            if (phases[i]!=TVMTNone)
                st->handPoints[i]=vncPointToDevicePoint(next.x[i],next.y[i]);
        }
        [gen sendContactPoints:st->handPoints phases:phases];
        const auto dispatch141=moved && st->armed139 ? tv115Now() : 0;
        if (st->idle140.enabled)
            st->idle140.contact(arrived,__atomic_load_n(&st->wire139,__ATOMIC_RELAXED),
                st->contact139.serial,down140,moved,eligible && !(next.mask & (next.mask-1)),!next.mask);
        // Store only cumulative path length, never log touch coordinates.
        auto &sample141=st->idle140.row;
        if (sample141.down && next.mask && st->hand.mask==next.mask) {
            const unsigned i=__builtin_ctz((unsigned)next.mask);
            const int dx=(int)next.x[i]-st->hand.x[i], dy=(int)next.y[i]-st->hand.y[i];
            const unsigned delta=(unsigned)((dx<0 ? -dx : dx)+(dy<0 ? -dy : dy));
            if (delta<=UINT32_MAX-sample141.travel) sample141.travel+=delta;
        }
        if (dispatch141) st->inbox139.put({event,dispatch141,gViewerEpoch.load(),
            sample141.move==event.move ? sample141.quality : 0u});
        unsigned count=__builtin_popcount(next.mask);
        if (count>st->maxTouches) {
            st->maxTouches=count;
            TVLog(@"V10.43 RFB phase=multitouch client=%s maxTouches=%u",st->clientId8,count);
        }
        if (!st->hand.mask && next.mask) {
            st->h264DownNs=start;
            __atomic_fetch_add(&st->h264RemoteDown,1u,__ATOMIC_RELAXED);
        }
        st->hand=next;
        tvmtOwner=next.mask?st:nullptr;
        __atomic_store_n(&st->remoteHeld,(unsigned)(next.mask!=0),__ATOMIC_RELAXED);
        __atomic_fetch_add(&st->h264RemotePointer,1u,__ATOMIC_RELAXED);
        __atomic_fetch_add(&st->h264InputWorkNs,tv115Now()-start,__ATOMIC_RELAXED);
    }
    if (!next.mask && st->idle140.row.down) tv140Log(st);
    return 1;
}
