// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV142Shadow.h"
#include <thread>
#include <cassert>
#include <cstdio>
using namespace tv142;
int main(){
    Sent p{1,8,100,210,240,260,2,12,1},q{1,9,250,290,310,311,3,13,1};
    Lost d{1,9,200,233,250,256,1};
    Evidence e{};
    assert(match(p,q,d,e) && e.pack==10 && e.ready==33 && e.discard==56 && e.release==60);
    p.pack=199; assert(match(p,q,d,e) && e.pack==-1);
    auto reject=[&](Lost bad){assert(!match(p,q,bad,e));};
    Lost t=d; t.epoch++;reject(t); t=d;t.count--;reject(t);t=d;t.rotation=3;reject(t);
    t=d;t.tick=251;reject(t);t=d;t.ready=255;reject(t);t=d;t.discard=247;reject(t);
    auto z=q;z.frame++;assert(!match(p,z,d,e)); z=q;z.seq++;assert(!match(p,z,d,e));
    z=q;z.epoch++;assert(!match(p,z,d,e));z=q;z.count++;assert(!match(p,z,d,e));
    Ticks ticks;
    Onset v{};
    ticks.tick(100);ticks.changed(100,102);
    ticks.tick(120);ticks.tick(140);ticks.tick(155);ticks.changed(155,159);
    ticks.tick(170);
    assert(ticks.measure(112,155,v) && v.firstDelay==8 && v.remaining==35 &&
           v.longest==20 && v.check==4 && v.count==3);
    assert(ticks.measure(155,155,v) && !v.firstDelay && !v.remaining && v.count==1);
    assert(!ticks.measure(100,155,v) && !ticks.measure(140,170,v));
    assert(!ticks.measure(95,100,v) && !ticks.measure(180,155,v));
    for(int i=1;i<50;i++)ticks.tick(170+i);
    assert(!ticks.measure(112,155,v));
    ticks.changed(219,234);
    assert(ticks.measure(211,219,v) && v.remaining==8 && v.count==9);
    Slot slot;
    assert(slot.put(d) && slot.get(t) && match(p,q,t,e));
    std::atomic<bool> go{false};
    std::thread a([&]{while(!go.load()){} for(unsigned n=1;n<=200000;n++)
        slot.put({n,n,n,n,n,n,3});});
    std::thread b([&]{go=true;for(unsigned n=1;n<=200000;n++){
        Lost r{};if(slot.get(r) && r.rotation==3)
        assert(r.source==r.count && r.count==r.epoch && r.epoch==r.tick && r.tick==r.ready && r.ready==r.discard);
    }});
    a.join();b.join();
    puts("PASS probe: identity, timing, generation, rotation, contention");
}
