// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV117Rate.h"
#include <cassert>
#include <cstdio>

int main() {
    TV117Rate s = {};
    uint64_t now = 1000;
    auto tick = [&](unsigned dt, unsigned wait, unsigned bytes=4700, unsigned write=1) {
        now += dt;
        return tv117Observe(s,true,now,bytes,write,wait);
    };
    auto lower = [&] {
        s = {};
        assert(tick(50,0,80000,40) == 3000000);
        assert(tick(50,0,80000,40) == 2500000);
    };
    // A 58 ms return gap every 25th small frame, with actual time for the wait.
    lower();
    for (unsigned i=1; i<=200; i++) {
        bool rare = i%25==0;
        tick(rare?68:20,rare?58:0);
    }
    std::printf("after 200 frames with isolated gaps: %u\n",s.bps);
    assert(s.bps==3000000);
    // Active congestion, long pauses and slow writes must never count as stable.
    lower();
    for(unsigned i=0;i<600;i++) assert(tick(i%4?20:70, i%4?0:52)==2500000);
    lower();
    for(unsigned i=1;i<=500;i++) assert(tick(i%22?20:180, i%22?0:160)==2500000);
    lower();
    for(unsigned i=1;i<=500;i++) assert(tick(20,0,4600,i%22?1:14)==2500000);
    lower();
    for(unsigned i=1;i<=500;i++) tick(20,0,i%24?5000:74000);
    assert(s.bps==3000000);
    lower();
    for(unsigned i=1;i<=200;i++){
        unsigned wait=i%10?0:54;
        assert(tick(wait?70:20,wait,i%10==9?69000:4600)<=2500000);
    }
    assert(s.bps==TV117Floor);
    lower();
    for(unsigned i=1;i<=60;i++) assert(tick(i%20?25:2000,0)==2500000);
    for(unsigned i=0;i<29;i++) assert(tick(100,0)==2500000);
    assert(tick(100,0)==2750000);
    assert(tv117Observe(s,false,now,99999,90,100)==TV117FullRate);
    puts("PASS isolated waits, frequent returns, sustained backpressure, idle, recovery and opt-out");
}
