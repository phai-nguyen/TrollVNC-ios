// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV121Push.h"
#include "../src/TV117Rate.h"
#include <cassert>
#include <cstdio>

static constexpr uint64_t ms = 1000000ULL;

static void testSamples() {
    // Selected paired ACKs. Times relative to the first event + 1s.
    // Not a simulation of changed traffic after adjusting the bitrate.
    struct Sample { uint32_t seq, timeMs, elapsedUs, holdUs; bool trigger; };
    const Sample samples[] = {
        {758,1000,327520,262495,true}, {812,3759,394020,315214,true},
        {824,4889,344010,159250,true}, {826,5015,392510,191337,false},
        {829,5728,712070,467342,false}, {830,5851,753790,195386,false},
        {831,5851,735760,4391,false}, {832,5981,252760,93142,false},
        {833,6006,154210,53887,true}, {1781,28297,313400,234100,true}
    };
    TV126Delivery d{};
    for (auto x : samples) {
        uint64_t now = x.timeMs * ms;
        tv126Observe(&d, true, x.seq, now, x.elapsedUs * 1000ULL, x.holdUs, false);
        const auto signal = tv126Take(&d, now);
        assert(!!signal.sampleNs == x.trigger);
        if (x.trigger) {
            assert(signal.seq == x.seq && signal.holdUs == x.holdUs);
            assert(tv126Current(&signal, now, 0));
            assert(!tv126Current(&signal, now + 600*ms, 0));
            assert(!tv126Current(&signal, now, signal.reservedNs / ms));
            assert(!tv126Current(&signal, now, now / ms - 1));
            assert(tv126Current(&signal, now, signal.reservedNs / ms - 1));
        }
        if (x.seq==829) assert(tv126Limited(&d, now));
        assert(!tv126Take(&d, now).sampleNs);
    }
}
static void testValidation() {
    TV126Delivery d{};
    auto observe = [&](uint64_t t, uint64_t elapsed, uint32_t hold,
                       bool enabled=true, bool refresh=false) {
        tv126Observe(&d, enabled, 0, t*ms, elapsed*ms, hold, refresh);
        return tv126Limited(&d,t*ms);
    };
    assert(!observe(1000,736,4391)); // slow round trip alone
    assert(!observe(1010,736,4391));
    assert(!observe(1020,200,0));
    assert(!observe(1030,200,UINT32_MAX));
    assert(!observe(1040,2001,150000));
    assert(!observe(3400,2001,150000));
    assert(!observe(1050,98,105000));
    assert(!observe(1060,200,150000,false));
    assert(!observe(1070,200,150000,true,true));
    assert(!observe(1080,79,55000));
    assert(!observe(1090,80,50000));
    assert(!observe(1490,80,50000)); // first strike expired
    assert(observe(1889,80,50000));
    assert(tv126Limited(&d,2488*ms));
    assert(!tv126Limited(&d,2489*ms));
    assert(!tv126Take(&d,2489*ms).sampleNs); // an idle screen
    assert(observe(2900,100,100000));
    assert(!observe(2950,100,100000,true,true));
    assert(!tv126Take(&d,2950*ms).sampleNs);
    assert(observe(3000,100,100000));
    assert(!observe(3050,100,100000,false));
    assert(!tv126Take(&d,3050*ms).sampleNs);
    assert(observe(3100,100,100000));
    assert(tv126Take(&d,3101*ms).sampleNs == 3100*ms); // sequence wrapped to 0
    assert(observe(4050,100,100000) && !tv126Take(&d,4050*ms).sampleNs);
    assert(observe(4100,100,100000) && tv126Take(&d,4100*ms).sampleNs);
    TV121Push p{};
    p.offered = true;
    for (unsigned i = 0; i<3; ++i) assert(tv121Reserve(&p,true,i==0,(4100+i)*ms));
    assert(tv122Due(&p,4200*ms));
    p.delivery = d;
    assert(!tv122Due(&p,4200*ms));
    tv121Stop(&p);
    assert(!p.delivery.pressureNs && !p.delivery.lastSignalNs && !p.blocked);
}
static void testRate() {
    TV117Rate s{};
    assert(tv117Observe(s,true,1000,36910,1,1) == 3000000);
    assert(tv117Observe(s,true,1330,8000,1,1,true) == 2750000);
    assert(tv117Observe(s,true,1450,8000,1,1,true) == 2750000);
    assert(!s.strikeMs && !s.goodFrames);
    assert(tv117Observe(s,true,2400,85000,120,1,true) == 2500000);
    for (unsigned i=0; i<8; ++i) tv117Observe(s,true,3500+i*1000,1000,1,2,true);
    assert(s.bps == TV117Floor);
    for (unsigned i=0; i<100; ++i) tv117Observe(s,true,11000+i*20,12000,1,2);
    assert(s.bps==TV117Floor);
    assert(tv117Observe(s,true,13000,12000,1,2) == TV117Floor+250000);
    for (unsigned i=0; i<660; ++i) tv117Observe(s,true,13020+i*20,12000,1,2);
    assert(s.bps==TV117FullRate);
    assert(tv117Observe(s,false,27000,60000,150,250,true)==TV117FullRate);
    assert(!s.busyMs);
}
int main() {
    testSamples();
    testValidation();
    testRate();
    puts("PASS delivery: selected ACK samples, timing, expiry, recovery, floor, reset");
}
