// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <cstdio>
#include <unistd.h>
#include <type_traits>
#include <initializer_list>
#include <sys/socket.h>
#include <rfb/rfb.h>
extern "C" {
#include <rfb/rfbregion.h>
}
#include "../src/TV140Idle.h"
#include "../src/TV115Window.h"
#include "../src/TV139Motion.h"

struct TVClientState {
    tv140::Study idle140;
    TV115Window h264Window;
    TV139Contact contact139;
    int h264Selected;
    uint64_t wire139;
    bool lanPasswordOK;
};
static void unexpected(const char *,...) { assert(false); }
rfbLogProc rfbErr=unexpected;
static TVClientState state;
static bool wifi=true,solo=true,gViewOnly;
static int gNativeMode=2,TV123Apple=2;
static double gScale=1;
static uint64_t now=tv140::ms;
static TVClientState *tvGetClientState(rfbClientPtr) {return &state;}
static uint64_t tv115Now() {return now;}
static bool tvLANSocketOnWiFi(int) {return wifi;}
static bool tv114SingleViewer() {return solo;}
#define TVLog(...) ((void)0)
#define TV140_HOST_TEST 1
#include "../src/TV140Idle.inc"

static void trials() {
    using namespace tv140;
    static_assert(std::is_trivial<Study>::value,"calloc state");
    Study s{};
    const uint64_t t=ms;
    assert(!s.timeout(t,t,false));
    s.offer(true,t);
    assert(!s.timeout(t,0,false));
    assert(!s.timeout(t,t,true));
    assert(s.timeout(t,t,false)==120000);
    assert(!s.due(t+119*ms,t,false));
    assert(s.due(t+120*ms,t,false));
    assert(!s.due(t+169*ms,t,false));
    assert(s.due(t+170*ms,t,false));
    assert(!s.due(t+171*ms,t+169*ms,false));
    assert(!s.timeout(t+169*ms+cap,t+169*ms,false));
    s.contact(t+cap,t,1,true,false,true);
    assert(s.row.down==1 && s.row.idleNs==cap);
    s={}; s.offer(true,t);
    unsigned expected[]={1,1,1,1,1,1,1,1};
    for(unsigned i=0;i<8;++i) {
        auto stamp=t+cap+(i+1)*3000*ms;
        const unsigned seq=10*i+2;
        s.read={stamp-100000,stamp-55000,stamp-49000,stamp-29000};
        s.contact(stamp,stamp-2250*ms,seq,true,false,true);
        assert(s.row.arm==expected[i] && s.row.trial==i+1 && s.row.first.dispatch==6);
        assert(s.row.downNs==stamp-t);
        assert(s.row.first.type==20 && s.row.first.body==29 && s.row.first.wait==45);
        s.contact(stamp+ms,stamp-2250*ms,seq+1,false,true,true);
        s.contact(stamp+2*ms,stamp-2250*ms,seq+2,false,true,true);
        assert(s.row.move==seq+1 && s.row.quality==i+1 && s.row.span==2000);
        s.contact(stamp+3*ms,stamp-2250*ms,seq+3,false,false,false);
        assert(!s.row.down);
    }
    for(unsigned gap : {999u,1000u,7000u,7001u}) {
        Study a{}; a.offer(true,t);
        const auto n=t+10000*ms;
        a.contact(n,n-gap*ms,90,true,false,true);
        assert(a.row.down && !a.row.quality);
        a.contact(n+ms,n-gap*ms,91,false,true,true);
        assert(a.row.quality==(unsigned)(gap>=1000 && gap<=7000));
    }
    assert(!s.live(s.window+duration));
    s.sent=budget-1;
    s.record(1,s.window+ms);
    assert(!s.live(s.window+ms));
    s.offer(false,t+ms);s.offer(true,t+2*ms);
    assert(s.stopped && s.sent==budget);
    Study z{};
    z.offer(true,t);
    z.record(-1,t+ms);
    assert(!z.live(t+2*ms) && z.errors==1);
    puts("PASS 120/50 ms, 12 s, renewable 240 s, equal pulse, touch exclusion, stamps, no restart, 1800 cap");
}

int main() {
    trials();
    using namespace tv140;
    int fd[2]; assert(!socketpair(AF_UNIX,SOCK_STREAM,0,fd));
    rfbClientRec cl{};
    auto &x=state;
    cl.sock=fd[0];cl.state=rfbClientRec::RFB_NORMAL;cl.preferredEncoding=50;
    pthread_mutex_init(&cl.sendMutex,nullptr);
    pthread_mutex_init(&cl.updateMutex,nullptr);
    pthread_mutex_init(&cl.outputMutex,nullptr);
    cl.modifiedRegion=sraRgnCreate();cl.copyRegion=sraRgnCreate();
    x.h264Selected=1;x.wire139=now;
    auto &p=x.h264Window.push;
    p.offered=p.running=true;
    tv140Offer(&cl,1);
    assert(!x.idle140.enabled);
    x.lanPasswordOK=true;wifi=false;
    tv140Offer(&cl,1);assert(!x.idle140.enabled);
    wifi=true;tv140Offer(&cl,1);assert(x.idle140.enabled);
    now+=start;
    // First interval and later intervals use the same pulse policy.
    auto tick=[&] { now+=interval; tv140Timeout(&cl); };
    for(auto m : {&cl.sendMutex,&cl.updateMutex,&cl.outputMutex}) {
        pthread_mutex_lock(m);tick();pthread_mutex_unlock(m);
    }
    ++p.pending;tick();--p.pending;
    p.refreshDue=true;tick();p.refreshDue=false;
    solo=false;tick();solo=true;
    x.contact139.mask=1;tick();x.contact139.mask=0;
    gScale=.5;tick();gScale=1;
    gViewOnly=true;tick();gViewOnly=false;
    gNativeMode=1;tick();gNativeMode=2;
    cl.newFBSizePending=TRUE;tick();cl.newFBSizePending=FALSE;
    sraRegionPtr reg=sraRgnCreateRect(0,0,1,1);
    sraRgnOr(cl.modifiedRegion,reg);tick();sraRgnMakeEmpty(cl.modifiedRegion);
    sraRgnOr(cl.copyRegion,reg);tick();sraRgnMakeEmpty(cl.copyRegion);
    unsigned char packet;
    assert(recv(fd[1],&packet,1,MSG_DONTWAIT)==-1);
    tick();
    assert(x.idle140.sent==1 && recv(fd[1],&packet,1,MSG_DONTWAIT)==1 && packet==217);
    for(int i=0;i<4;i++){tv140Stamp(&cl,i);now+=1000;}
    x.idle140.contact(now,x.wire139,1,true,false,true);
    assert(x.idle140.row.count==1 && x.idle140.row.first.body==1);
    tv140Log(&x);assert(!x.idle140.row.down);
    int n=0;while(n<100000 && writeOne(fd[0])==1)++n;
    assert(n>0 && n<100000 && writeOne(fd[0])==0);
    close(fd[1]);assert(writeOne(fd[0])==-1);close(fd[0]);
    sraRgnDestroy(reg);sraRgnDestroy(cl.modifiedRegion);sraRgnDestroy(cl.copyRegion);
    pthread_mutex_destroy(&cl.sendMutex);pthread_mutex_destroy(&cl.updateMutex);pthread_mutex_destroy(&cl.outputMutex);
    puts("PASS authenticated opt-in, constant study pulse, pressure, locks, pending frame, resize, full socket, disconnect");
}
