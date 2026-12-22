// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV123Native.h"
#include <cassert>
#include <cstdio>
#include <vector>

static void testLayout(unsigned sw,unsigned sh,int q) {
    const size_t rw = q&1 ? sh : sw, rh = q&1 ? sw : sh;
    const size_t dw = (rw+3)&~3u, dh = (rh*dw+rw/2)/rw;
    assert(tv123Layout(sw,sh,dw,dh,q));
    // Independent forward rotation, followed by edge replication.
    std::vector<uint32_t> rotated(rw*rh);
    for (size_t v=0;v<sh;++v) for (size_t u=0;u<sw;++u) {
        size_t x = q==1 ? sh-1-v : q==2 ? sw-1-u : q==3 ? v : u;
        size_t y = q==1 ? u : q==2 ? sh-1-v : q==3 ? sw-1-u : v;
        rotated[y*rw+x]=(uint32_t)(v*sw+u);
    }
    for (size_t y=0;y<dh;++y) for (size_t x=0;x<dw;++x) {
        size_t u=0,v=0;
        tv123Source(sw,sh,q,x,y,u,v);
        assert(u<sw && v<sh);
        assert(v*sw+u==rotated[(y<rh ? y : rh-1)*rw+(x<rw ? x : rw-1)]);
    }
}

static void testAppleDrops() {
    for (int mask=0;mask<128;++mask) {
        const bool retry = mask == (1|4|8|16|32);
        // Dropped, forced IDRs are retried only with ForceKeyFrame still set.
        for (int force=0;force<2;++force) {
            const bool allowed=tv129Retry(mask&1,mask&2,force,mask&4,mask&8,mask&16,mask&32,mask&64);
            assert(allowed == (retry || (force && mask == (1|2|4|8|16|32))));
        }
    }
    assert(tv124PTS(9001,8)==9);
    assert(tv124PTS(9002,9)==10);
    assert(tv124PTS(101000,10)==101);
    TV124Apple a={};
    assert(tv124Ready(a,1244,2212));
    tv124Sent(a,true,false);
    tv124Sent(a,true,true);
    assert(a.sent==2 && a.recovered==1 && tv124Ready(a,1244,2212));
    tv124Backoff(a);
    for (int i=0;i<120;++i) {
        assert(!tv124Ready(a,1244,2212));
        tv124Sent(a,false,false);
    }
    assert(tv124Ready(a,1244,2212));
    tv124Backoff(a);
    for (int i=0;i<20000;++i) {
        tv124Sent(a,false,false);
        assert(!tv124Ready(a,1244,2212));
    }
    assert(tv124Ready(a,2208,1242));
    assert(a.strikes==0 && a.cooldown==0 && a.switches==2 && a.sent==2 && a.recovered==1);
    tv124Backoff(a);
    assert(tv124Ready(a,1244,2212));
    assert(a.strikes==0 && a.switches==3);
    puts("PASS Apple drop classification, increasing PTS, 120-frame backoff, retry cap and resize");
}

int main() {
    // Metal prepares asynchronously, so the first session can be CPU.
    bool attempted=false;
    unsigned sessions=0;
    for (bool direct : {false,true,false,true}) {
        if (tv132Configure(!sessions,direct,attempted)) {
            ++sessions;
            attempted=direct; // also retained on unsupported/prepare fallback
        }
        if (direct) assert(attempted);
    }
    assert(sessions==2);
    assert(tv132Configure(true,true,true)); // resize
    assert(!tv132Configure(false,false,false)); // ordinary CPU path

    for (int mode = 0; mode <= 2; ++mode) {
        for (int m = 0; m < 16; ++m) {
            const bool eligible = tv132Speed(mode, m&1, m&2, m&4, m&8 ? 60 : 30);
            assert(eligible == (mode == TV123Native && m == 15));
            for (bool published : {false,true})
                assert(tv132Inline(mode == TV123Apple, eligible, m&1, published) ==
                       (published && (m&1) && (mode == TV123Apple || eligible)));
        }
    }
    puts("PASS full-size direct B speed eligibility and published callback gate");
    testAppleDrops();
    for (int q=0;q<4;++q) {
        testLayout(1242,2208,q);
        testLayout(1080,1920,q);
        assert(!tv123Layout(1242,2208,628,1116,q));
    }
    assert(!tv123Layout(1242,2208,1244,2211,0));
    assert(!tv123Layout(1242,2208,1244,2212,-1));
    assert(!tv123Layout(1242,2208,1244,2212,4));
    assert(!tv123Layout(1242,2208,1244,2220,0));
    assert(!tv123Layout(1242,2208,1244,2212,1));
    assert(!tv123Layout(0,0,4,4,0));
    assert(!tv123Layout(2048,2048,2048,2048,0));
    assert(tv123Mode(0)==0 && tv123Mode(1)==1 && tv123Mode(2)==2);
    assert(!tv123Mode(-1) && !tv123Mode(3));
    for(int bits=0;bits<32;++bits) {
        bool full=bits&1, single=bits&2, failed=bits&4, direct=bits&8, active=bits&16;
        assert(!tv123LowLatency(0,full,single,failed,direct,active));
        assert(!tv123LowLatency(1,full,single,failed,direct,active));
        assert(tv123LowLatency(2,full,single,failed,direct,active)==
               (full && single && !failed && (direct || active)));
    }
    TV123Times times={};
    assert(!tv123P95(times));
    for(unsigned ms=1;ms<=100;++ms) tv123Observe(times,ms*1000000ULL,ms%2==0);
    assert(tv123P95(times)==95 && times.direct==50);
    times={};
    tv123Observe(times,1000001,false);
    assert(tv123P95(times)==2);
    tv123Observe(times,1700000000,false);
    assert(tv123P95(times)==251);
    puts("PASS full-scale Metal geometry, 4 rotations, edge padding, A/B/C eligibility, encoder p95");
}
