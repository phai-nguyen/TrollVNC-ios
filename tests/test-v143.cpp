// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV140Idle.h"
#include <cassert>
#include <cstdio>
#include <type_traits>

using namespace tv140;
int main() {
    static_assert(std::is_trivial<Study>::value);
    Study s{};
    uint64_t t=ms;
    s.offer(true,t);
    assert(s.timeout(t,t,false)==120000);
    assert(!s.due(t+start-1,t,false));
    // A completely quiet screen stops even if the initial offer was repeated.
    for(unsigned i=0;i<238;i++) {
        auto n=t+start+i*interval;
        assert(s.due(n,t,false));
        s.record(1,n);
        assert(!s.due(n+interval-1,t,false));
    }
    assert(s.sent==238 && s.tailSent==80 && s.attempts==238);
    s.offer(true,t+12000*ms);
    assert(!s.timeout(t+12000*ms,t,false));
    assert(!s.timeout(t+20000*ms,t,false));
    auto now=t+duration;
    assert(!s.live(now));
    s.offer(true,now);
    assert(!s.live(now));
    s.contact(now,t,1,true,false,false);
    assert(!s.live(now) && !s.row.down);
    s.contact(now+ms,t,2,true,false,true);
    assert(s.live(now+ms) && !s.row.wasLive && s.row.down==2);
    s.contact(now+5*ms,t,3,false,true,true);
    s.contact(now+7*ms,t,4,false,false,true,true);
    assert(s.row.rxMoveUs==4000 && s.row.up==4 && s.row.span==6000);
    assert(s.row.wireIdleNs==duration+ms && !s.row.quality);
    assert(!s.timeout(now+8*ms,t,true));
    assert(s.timeout(now+8*ms,t,false)==119000);
    // A moving picture alone must not extend the absolute bounds.
    auto base=now+ms;
    assert(!s.timeout(base+duration,base+duration-ms,false));
    assert(!s.live(base+duration));
    // More than 4 minutes with valid input. Sent is cumulative, never reset.
    Study w{};
    w.offer(true,t);
    for(unsigned i=0;i<32;i++) {
        auto wire=t+i*10000*ms;
        for(unsigned j=0;j<190;j++) {
            const auto n=wire+start+j*interval;
            assert(w.due(n,wire,false));
            w.record(1,n);
        }
        auto stamp=wire+9800*ms;
        unsigned id=3*i+1;
        w.contact(stamp,wire,id,true,false,true);
        assert(w.row.wasLive && w.row.sent==190*(i+1) && w.row.count==190);
        w.contact(stamp+100000,wire,id+1,false,true,true);
        w.contact(stamp+ms,wire,id+2,false,false,true,true);
        assert(w.row.up==id+2 && w.row.rxMoveUs==100 && !w.row.quality);
    }
    assert(w.sent==6080 && w.renewals==32 && w.live(t+320000*ms));
    // Repeated screen changes without a touch still hit the per-window limit.
    Study z{};z.offer(true,t);
    for(unsigned i=0;i<budget;i++) {
        auto n=t+start+i*interval+start*(i/100);
        auto wire=n-start-(i%100)*interval;
        assert(z.due(n,wire,false)); z.record(1,n);
    }
    now=t+100000*ms;
    assert(!z.live(now) && !z.timeout(now,now-ms,false));
    z.contact(now,now-2000*ms,1,true,false,true);
    z.contact(now+ms,now-2000*ms,2,false,true,true);
    assert(z.live(now+ms) && !z.row.wasLive && !z.row.quality);
    assert(z.due(now+ms+start,now,false));
    z.record(0,now+ms+start);
    assert(z.attempts==budget+1 && z.sent==budget);
    assert(!z.due(now+ms+start+1,now,false));
    z.record(-1,now+200*ms);
    z.contact(now+250*ms,now,3,true,false,true);
    assert(z.stopped && z.errors==1 && !z.live(now+250*ms));
    w.offer(false,t+321000*ms);w.offer(true,t+322000*ms);
    w.contact(t+323000*ms,t,100,true,false,true);
    assert(!w.live(t+323000*ms));
    puts("PASS idle renewal, 12s cutoff, 6080 cumulative pulses, no reset by video, expiry, touch timing and failure stops");
}
