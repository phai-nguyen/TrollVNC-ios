// SPDX-License-Identifier: GPL-2.0-only
// Only a password-authenticated, local, direct TCP viewer explicitly offering
// TVI1 with TVP1. No application data and no additional framebuffer request.
extern "C" void tv140Offer(rfbClientPtr cl,int offered) {
    auto *s=tvGetClientState(cl);
    if (!s) return;
    const bool ok=offered && s->lanPasswordOK && !cl->viewOnly && !gViewOnly &&
        !cl->reverseConnection && !cl->sslctx && !cl->wsctx && cl->sock>=0 &&
        cl->preferredEncoding==50 && tvLANSocketOnWiFi(cl->sock);
    s->idle140.offer(ok,tv115Now());
    if (offered)
        TVLog(@"V10.40 RFB50 client=%s phase=offer140 enabled=%d periodMs=50 idleMs=120 capMs=8000 durationMs=240000 budget=1800",s->clientId8,(int)ok);
}
static bool tv140Allowed(rfbClientPtr cl,TVClientState *s) {
    return s && s->idle140.enabled && s->lanPasswordOK && cl->sock>=0 &&
        cl->state==rfbClientRec::RFB_NORMAL && !cl->onHold &&
        !cl->viewOnly && !gViewOnly && !cl->reverseConnection && !cl->sslctx && !cl->wsctx &&
        gNativeMode==TV123Apple && gScale==1.0 && tv114SingleViewer() &&
        __atomic_load_n(&s->h264Selected,__ATOMIC_RELAXED);
}
extern "C" unsigned tv140WaitUs(rfbClientPtr cl) {
    if (!cl || cl->state!=rfbClientRec::RFB_NORMAL) return 0;
    auto *s=tvGetClientState(cl);
    if (!tv140Allowed(cl,s)) return 0;
    return s->idle140.timeout(tv115Now(),__atomic_load_n(&s->wire139,__ATOMIC_RELAXED),s->contact139.mask!=0);
}
extern "C" void tv140Stamp(rfbClientPtr cl,int stage) {
    if (!cl || cl->state!=rfbClientRec::RFB_NORMAL) return;
    auto *s=tvGetClientState(cl);
    if (!s || !s->idle140.enabled) return;
    auto &r=s->idle140.read;
    const uint64_t now=tv115Now();
    switch(stage) {
        case 0:r={now,0,0,0};break;   // before select
        case 1:r.ready=now;break;     // immediately after readable
        case 2:r.type=now;break;      // before first byte
        case 3:r.body=now;break;      // before remaining 27 bytes
    }
}
static int tv140Try(rfbClientPtr cl,TVClientState *s,uint64_t wire,bool on) {
    if (pthread_mutex_trylock(&cl->sendMutex)) return 0;
    int result=0;
    if (!pthread_mutex_trylock(&cl->updateMutex)) {
        const auto &p=s->h264Window.push;
        if (tv140Allowed(cl,s) && cl->preferredEncoding==50 && cl->scaledScreen==cl->screen &&
            !cl->newFBSizePending && p.offered && p.running && !p.pending && !p.refreshDue &&
            sraRgnEmpty(cl->modifiedRegion) && sraRgnEmpty(cl->copyRegion) &&
            __atomic_load_n(&s->wire139,__ATOMIC_RELAXED)==wire &&
            !pthread_mutex_trylock(&cl->outputMutex)) {
            bool empty=false;
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
            struct tcp_connection_info info={};
            socklen_t len=sizeof(info);
            empty=getsockopt(cl->sock,IPPROTO_TCP,TCP_CONNECTION_INFO,&info,&len)==0 &&
                len>=offsetof(struct tcp_connection_info,tcpi_snd_sbbytes)+sizeof(info.tcpi_snd_sbbytes) &&
                info.tcpi_snd_sbbytes==0;
#elif defined(TV140_HOST_TEST)
            empty=true;
#endif
            if (empty) result=on ? tv140::writeOne(cl->sock) : 2;
            pthread_mutex_unlock(&cl->outputMutex);
        }
        pthread_mutex_unlock(&cl->updateMutex);
    }
    pthread_mutex_unlock(&cl->sendMutex);
    return result;
}
extern "C" void tv140Timeout(rfbClientPtr cl) {
    auto *s=tvGetClientState(cl);
    if (!tv140Allowed(cl,s)) return;
    auto &idle=s->idle140;
    const auto wire=__atomic_load_n(&s->wire139,__ATOMIC_RELAXED);
    if (!idle.due(tv115Now(),wire,s->contact139.mask!=0)) return;
    const bool on=tv140::Study::arm(idle.trials)!=0;
    const int result=tv140Try(cl,s,wire,on);
    if (result!=2) idle.record(result,tv115Now());
}
static void tv140Log(TVClientState *s) {
    auto &t=s->idle140.row;
    if (!t.down) return;
    TVLog(@"V10.40 RFB50 client=%s phase=idle140 down=%llu move=%llu trial=%u arm=%u idleUs=%llu rxDownUs=%llu pulses=%u sent=%u lastUs=%u skip=%u downWaitUs=%u downReadyUs=%u downTypeUs=%u downBodyUs=%u moveWaitUs=%u moveReadyUs=%u moveTypeUs=%u moveBodyUs=%u",
        s->clientId8,(unsigned long long)t.down,(unsigned long long)t.move,t.trial,t.arm,
        t.idleNs/1000ULL,t.downNs/1000ULL,t.count,t.sent,t.ago,t.misses,
        t.first.wait,t.first.dispatch,t.first.type,t.first.body,
        t.second.wait,t.second.dispatch,t.second.type,t.second.body);
    t={};
}
