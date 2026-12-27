// SPDX-License-Identifier: GPL-2.0-only
// Compile the production sender against the pinned RFB types. Stand-ins
// model the single full request and two distinct completed pixel buffers.
#include "../src/TV136Handoff.h"
#include "../src/TV114Publish.h"
#include "../src/TV123Native.h"
#include <cassert>
#include <cstdio>
#include <thread>
#include <initializer_list>
#include <rfb/rfb.h>
extern "C" {
#include <rfb/rfbregion.h>
}
struct sraRegion { bool dirty; };
extern "C" rfbBool sraRgnEmpty(const sraRegion *r) { return !r->dirty; }
extern "C" void sraRgnOr(sraRegion *to,const sraRegion *from) { to->dirty|=from->dirty; }
#ifndef TV136_LINK_GUARD
extern "C" int tv136LockSolo(rfbClientPtr cl) {
    return cl->screen->clientHead==cl && !cl->prev && !cl->next;
}
extern "C" void tv136UnlockSolo() {}
#else
extern "C" void installRealGuard();
#endif
using CVPixelBufferRef=int*;
static constexpr uint64_t ms=1000000;
static uint64_t now=119*ms;
static uint64_t tv115Now() { return now; }
static int pixels[2]={1,2};
static int metal[2]={10,20};
static void *gFrontBuffer=&pixels[0], *gBackBuffer=&pixels[1];
static auto gMetalBack=&metal[1], gMetalFront=&metal[0];
static pthread_mutex_t gMetalMutex=PTHREAD_MUTEX_INITIALIZER;
static tv136::Window g136Window;
static rfbScreenInfo screen{};
static auto gScreen=&screen;
static int gWidth=2208,gHeight=1242,gNativeMode=TV123Apple,g135BackRotation=3;
static std::atomic<int> gRotationQuad{3};
static std::atomic<uint64_t> gPublished{0},gViewerEpoch{2};
static bool gOrientationSyncEnabled=true, single=true;
static bool tv114SingleViewer(){ return single; }
static bool tv123FullViewer(int q){ return q==3 && single; }
static unsigned retiredCount;
static void CVPixelBufferRelease(int *p){ assert(p==&metal[0]); ++retiredCount; }
static struct Stamp { uint64_t source,ready; } gStampBack={100*ms,114*ms};
static int *tv122ExchangeLocked(void *p,uint64_t t) {
    assert(p==&pixels[1] && t==now);
    auto old=gMetalFront;
    gMetalFront=gMetalBack;
    gMetalBack=nullptr;
    return old;
}
static struct State {
    int h264Selected,h264Refresh,h264DecoderRecovery;
    TV115Window h264Window;
    tv136::Metrics handoff;
} state{};
static State *tvGetClientState(rfbClientPtr) { return &state; }
#include "../src/TV136Sender.inc"
#include "../src/TV138Capture.h"
static TV114Publish gPublish;
static TV129Wake gPublishWake;
static uint64_t gTickStart=117*ms;
static bool canRender=true;
static bool tv122DirectCapture() { return canRender; }
#define clock_gettime_nsec_np(clock) tv115Now()
#include "../src/TV138Capture.inc"
#undef clock_gettime_nsec_np
static bool earlyRead() {
    tv138::Capture loan;
    return g136Window.active();
}
static void testScope() {
    if (!TV136_HANDOFF) {
        assert(!earlyRead());
        return;
    }
    gPublish.offer(2);
    assert(earlyRead()==bool(TV138_EARLY));
    assert(!g136Window.active() && gPublish.pending);
    ++now;
    assert(!earlyRead());
    --now;
    canRender=false;
    assert(!earlyRead());
    canRender=true;
    gRotationQuad=0;
    assert(!earlyRead());
    gRotationQuad=3;
    gViewerEpoch=3;
    assert(!earlyRead());
    gViewerEpoch=2;
    {
        tv138::Capture loan;
        assert(g136Window.duringProbe()==bool(TV138_EARLY));
        loan.direct();
        assert(g136Window.active() && !g136Window.duringProbe());
        assert(g138RenderBoundary==now);
        loan.finish();
        loan.finish();
    }
    assert(!g136Window.active() && gPublish.pending);
    gPublish.complete();
}

static void race() {
    tv136::Window w;
    constexpr unsigned N=25000;
    std::atomic<unsigned> ready{0},done{0};
    unsigned published=0,arrived=0,early=0;
    std::thread out([&] {
        for(unsigned j=1;j<=N;++j) {
            while (ready.load()<j) std::this_thread::yield();
            const auto released=(100ULL*j+18)*ms;
            if (w.tryOnce(2,released,[&](const tv136::Offer &o){
                assert(o.source==100ULL*j*ms);
                early+=w.duringProbe();
                return true;
            })) ++published;
            done.store(j);
        }
    });
    for(unsigned j=1;j<=N;++j) {
        const auto t=100ULL*j*ms;
        assert(w.open({2,t,t+14*ms,t+17*ms,3},t+17*ms,TV138_EARLY));
        if (j%4==1) w.rendering();
        ready.store(j);
        if (j%4==2) w.rendering();
        if (j%4==0) while (done.load()<j) std::this_thread::yield();
        arrived+=w.close();
        assert(!w.duringProbe());
        while(done.load()<j) std::this_thread::yield();
    }
    out.join();
    assert(published==arrived && arrived>=N/4 && !w.active());
    assert(TV138_EARLY ? early>=N/4 : early==0);
}

int main() {
    testScope();
    tv136::Metrics probe{};
    probe.movedAt(ms,19*ms,true);
    probe.sent(ms,33*ms); probe.sent(ms,33*ms);
    probe.movedAt(2*ms,19*ms,true); probe.sent(3*ms,35*ms);
    probe.movedAt(4*ms,22*ms,false); probe.sent(4*ms,36*ms);
    assert(probe.moved==3 && probe.written==2 && probe.earlyMoved==2 && probe.earlyWritten==1);
    tv136::Metrics m{};
    m.movedAt(ms,20*ms);
    m.sent(ms,34*ms); m.sent(ms,34*ms);
    m.movedAt(2*ms,20*ms); m.sent(3*ms,36*ms);
    for (unsigned j=3;j<19;++j) m.sent((j+1)*ms,(j+34)*ms);
    m.sent(21*ms,122*ms);
    assert(m.written==1 && m.moved==2 && m.p95()==33 && m.over33==1);
    m.sent(20*ms,130*ms);
    assert(m.reordered==1 && m.p95()==101);
    auto &w=state.h264Window;
    w.offered=w.pushing=w.push.offered=w.push.running=true;
    w.push.pending=2;
    state.h264Selected=1;
    rfbClientRec c{};
    c.screen=c.scaledScreen=&screen;
    screen.clientHead=&c;
    c.state=rfbClientRec::RFB_NORMAL;
    c.preferredEncoding=50;
    sraRegion rq{true},mod{},copy{};
    c.requestedRegion=&rq; c.modifiedRegion=&mod; c.copyRegion=&copy;
    assert(!pthread_mutex_init(&c.sendMutex,nullptr));
    assert(!pthread_mutex_init(&c.updateMutex,nullptr));
    assert(!pthread_cond_init(&c.updateCond,nullptr));
    tv136::Offer o{2,100*ms,114*ms,117*ms,3};
    assert(o.fresh(119*ms) && !o.fresh(119*ms+1));
    assert(!g136Window.open({2,0,0,0,1},0));
    assert(!g136Window.open({2,100*ms,118*ms,117*ms,3},119*ms));
    assert(!g136Window.open({2,100*ms,114*ms,117*ms,0},119*ms));
    const auto send=[&](){return tv136TryHandoff(&c,2,118*ms);};
    assert(!send());
    TV114Publish pub;
    pub.offer(2);
    assert(pub.retry()==2);
    assert(g136Window.open(o,117*ms)==!!TV136_HANDOFF);
    if (TV136_HANDOFF) {
        assert(!g136Window.open(o,117*ms));
        assert(!send()); // no client-list hook installed
#ifdef TV136_LINK_GUARD
        installRealGuard();
#else
        tv136InstallSolo(tv136LockSolo,tv136UnlockSolo);
#endif
        assert(!tv136TryHandoff(&c,1,118*ms));
        assert(!tv136TryHandoff(&c,2,117*ms-1));
        assert(!tv136TryHandoff(&c,2,119*ms+1));
        ++now; assert(!send()); --now;
        gViewerEpoch=3; assert(!send()); gViewerEpoch=2;
        gRotationQuad=1; assert(!send()); gRotationQuad=3;
        c.next=&c; assert(!send()); c.next=nullptr;
        single=false; assert(!send()); single=true;
        c.state=rfbClientRec::RFB_SHUTDOWN; assert(!send()); c.state=rfbClientRec::RFB_NORMAL;
        c.sock=-1; assert(!send()); c.sock=0;
        c.newFBSizePending=1; assert(!send()); c.newFBSizePending=0;
        c.preferredEncoding=0; assert(!send()); c.preferredEncoding=50;
        state.h264DecoderRecovery=1; assert(!send()); state.h264DecoderRecovery=0;
        state.h264Refresh=1; assert(!send()); state.h264Refresh=0;
        rq.dirty=false; assert(!send()); rq.dirty=true;
        mod.dirty=true; assert(!send()); mod.dirty=false;
        w.push.blocked=true; assert(!send()); w.push.blocked=false;
        w.push.pending=3; assert(!send()); w.push.pending=2;
        w.push.link.pressureNs=118*ms; assert(!send()); w.push.link.pressureNs=0;
        w.push.refreshDue=true; assert(!send()); w.push.refreshDue=false;
        w.push.extra=true; assert(!send()); w.push.extra=false;
        ++gStampBack.source; assert(!send()); --gStampBack.source;
        for(auto *lock:{&c.sendMutex,&c.updateMutex,&gMetalMutex}) {
            assert(!pthread_mutex_lock(lock));
            std::thread other([&]{ assert(!send()); });
            other.join();
            assert(!pthread_mutex_unlock(lock));
        }
        assert(!g136Window.close());
        assert(!send() && pub.valid(2) && pub.timer);
        assert(!retiredCount && !mod.dirty && gFrontBuffer==&pixels[0]);
        // An early scope on an unchanged tick closes exactly once.
        if (TV138_EARLY) {
            gPublish.offer(2);
            {
                tv138::Capture loan;
                assert(g136Window.active() && g136Window.duringProbe());
                w.push.blocked=true; assert(!send()); w.push.blocked=false;
                ++now; assert(!send()); --now;
                gViewerEpoch=3; assert(!send()); gViewerEpoch=2;
            }
            assert(!g136Window.active() && gPublish.pending && !mod.dirty);
        }
        gPublish.offer(2);
        gPublishWake.request();
        {
            tv138::Capture loan;
            // Release between the first publish try and the direct render.
            if (TV138_EARLY) {
                assert(g136Window.duringProbe());
                assert(send());
                loan.direct();
                assert(!send());
            } else {
                assert(!send());
                loan.direct();
                assert(send() && !send());
            }
        }
        assert(!gPublish.pending && !gPublishWake.take() && !g136Window.active());
        assert(state.handoff.earlyMoved==unsigned(TV138_EARLY));
        state.handoff.sent(o.source,133*ms);
        assert(state.handoff.earlyWritten==unsigned(TV138_EARLY));
        pub.complete();
        assert(!pub.pending && pub.timer && retiredCount==1);
        assert(gScreen->frameBuffer==(char*)&pixels[1] && gBackBuffer==&pixels[0]);
        assert(gMetalFront==&metal[1] && !gMetalBack && mod.dirty && rq.dirty);
        assert(w.push.pending==2 && !w.push.extra && gPublished==1);
        assert(state.handoff.moved==1 && state.handoff.peakAge==19*ms);
        race();
    } else {
        assert(!send() && pub.valid(2) && pub.timer && !gPublished);
        assert(!retiredCount && !mod.dirty);
    }
    assert(!pthread_mutex_destroy(&c.sendMutex));
    assert(!pthread_mutex_destroy(&c.updateMutex));
    assert(!pthread_cond_destroy(&c.updateCond));
    std::printf("V10.38 PASS handoff=%d early=%d\n",TV136_HANDOFF,TV138_EARLY);
}
