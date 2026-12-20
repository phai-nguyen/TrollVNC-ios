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
    if (gViewOnly || cl->viewOnly || next.cancel ||
        next.width!=gWidth || next.height!=gHeight) {
        tvmtRelease(st);
        return 1;
    }
    const uint64_t start=tv115Now();
    STHIDEventGenerator *gen=[STHIDEventGenerator sharedGenerator];
    @synchronized(gen) {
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
        unsigned count=__builtin_popcount(next.mask);
        if (count>st->maxTouches) {
            st->maxTouches=count;
            TVLog(@"V10.29.2 RFB phase=multitouch client=%s maxTouches=%u",st->clientId8,count);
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
    return 1;
}
