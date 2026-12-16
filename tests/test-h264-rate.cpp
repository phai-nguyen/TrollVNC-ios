// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV117Rate.h"
#include "../src/TV126Delivery.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <random>
#include <type_traits>

// The old policy ignored a long return after a large write if the
// overall gap exceeded 600 ms. A severe, bounded signal gets one small
// step. Keep the ordinary two-strike rule and avoid duplicate penalties.
static void testBursts() {
    TV117Rate rate{};
    auto observe = [&](uint64_t ms, size_t size, uint64_t write, uint64_t wait) {
        return tv117Observe(rate, true, ms, size, write, wait);
    };
    constexpr unsigned full = TV117FullRate;
    assert(observe(1000,58590,1,0)==full);
    assert(observe(1825,66542,1,814)==full-250000);
    assert(observe(1970,10000,1,140)==full-250000);
    assert(observe(2300,231411,101,1)==full-250000); // guard period
    assert(observe(2670,5000,1,355)==full-250000); // no double penalty
    rate={};
    assert(observe(1000,231411,354,0)==full-250000);
    assert(observe(1400,4000,1,350)==full-250000);
    assert(observe(2000,220387,53,0)==full-250000);
    assert(observe(2300,6000,1,267)==full-250000);
    rate={};
    assert(observe(1000,5882,1,0)==full);
    assert(observe(1350,9000,1,330)==full); // small payload
    assert(observe(1370,60000,1,0)==full);
    assert(observe(4370,70000,1,340)==full); // long idle
    assert(observe(5500,6000,1,1100)==full); // unbounded pause
    assert(observe(5510,49152,1,0)==full);
    assert(observe(5800,49153,1,260)==full);
    assert(observe(6060,60000,1,250)==full-250000);
    assert(tv117Observe(rate,false,6500,80000,350,350)==full);
    assert(!rate.busyMs);
    for (unsigned i=0; i<100; ++i) observe(7000+600*i,80000,120,20);
    assert(rate.bps==TV117Floor);
    for (unsigned i=0; i<750; ++i) observe(67000+i*20,5000,1,2);
    assert(rate.bps==TV117FullRate);

    // Busy video can postpone a periodic key. Immediate full updates,
    // first frame, explicit opt-out and the hard ceiling always win.
    constexpr uint64_t sec=1000000000ULL;
    rate={};
    observe(4800,58590,2,0);
    assert(tv120KeySeconds(4,true)==8);
    assert(tv120KeySeconds(4,false)==4 && tv120KeySeconds(2,true)==2);
    assert(tv120KeyDue(rate,5*sec,0,4,true,false,0));
    assert(tv120KeyDue(rate,5*sec,sec,4,true,true,0));
    assert(tv120KeyDue(rate,5*sec,sec,4,false,false,0));
    assert(tv120KeyDue(rate,5*sec,sec,2,true,false,0));
    assert(!tv120KeyDue(rate,5*sec,sec,4,true,false,0));
    assert(tv120KeyDue(rate,6*sec,sec,4,true,false,0));
    assert(!tv120KeyDue(rate,6*sec,sec,4,true,false,814));
    assert(tv120KeyDue(rate,9*sec,sec,4,true,false,814));
    assert(!tv120KeyDue(rate,2*sec,sec,4,true,false,0));
}

static void testPresets() {
    for (double invalid : {-1., 0., 4., 5.1, 9., 10.5, 1e20})
        assert(tv127SelectedRate(invalid) == TV117FullRate);
    for (unsigned mbps : {3U, 5U, 10U}) {
        const unsigned target = tv127SelectedRate(mbps);
        assert(target == mbps * 1000000U);
        TV117Rate s{};
        TV126Delivery feedback{};
        uint64_t now = 1000;
        assert(tv117Observe(s,true,now,6000,1,0,false,target) == target);
        unsigned seq = 0;
        const unsigned ten[] = {7500000,5500000,4000000,3000000};
        const unsigned five[] = {3750000,3000000};
        while (s.bps > TV117FullRate) {
            constexpr uint64_t ms = 1000000ULL;
            now += 1100;
            tv126Observe(&feedback,true,++seq,now*ms,145*ms,119000,false);
            const auto signal = tv126Take(&feedback,now*ms);
            assert(tv126Current(&signal,now*ms,s.changedMs));
            assert(seq <= (mbps == 10 ? 4U : 2U));
            const unsigned next = mbps == 10 ? ten[seq-1] : five[seq-1];
            assert(tv117Observe(s,true,now,7000,1,1,true,target) == next);
            assert(tv117Observe(s,true,now+200,7000,1,1,true,target) == next);
        }
        assert(seq == (mbps == 10 ? 4U : mbps == 5 ? 2U : 0U));
        for (unsigned i = 0; i < 12; ++i)
            tv117Observe(s,true,now+=1100,6000,1,1,true,target);
        assert(s.bps == TV117Floor);
        for (unsigned i = 0; i < 3000; ++i) {
            const unsigned before = s.bps;
            tv117Observe(s,true,now+=17,6000,1,1,false,target);
            assert(s.bps >= before && s.bps <= target);
            assert(s.bps - before <= (before < TV117FullRate ? 250000U : 500000U));
        }
        assert(s.bps == target);
        // A 3.75 Mbps target must recover to exactly 5, never 5.25.
        if (mbps == 5) {
            assert(tv117Observe(s,true,now+=1000,6000,1,0,true,target) == 3750000);
            for (unsigned i = 0; i < 420; ++i)
                assert(tv117Observe(s,true,now+=17,6000,1,0,false,target) <= target);
            assert(s.bps == target);
        }
        std::mt19937 rng(6707);
        for (int i = 0; i < 100000; ++i) {
            now += 10 + rng()%90;
            const bool on = (i%401) != 0;
            const unsigned bytes = 2000 + rng()%140000, write = rng()%55, wait = rng()%105;
            const unsigned value = tv117Observe(s,on,now,bytes,write,wait,rng()%160==0,target);
            assert(value >= TV117Floor && value <= target && value%250000 == 0);
            if (!on) assert(value == target);
        }
    }
    puts("PASS 300000 updates, 3/5/10 Mbps, feedback, cooldown, recovery and manual mode");
}

static void testSustainedPressure() {
    TV117Rate s{};
    s.bps = 7500000;
    auto interval = [&](bool on, unsigned captured, unsigned sent, unsigned full,
                        unsigned encodeMs, unsigned gapMs) {
        return tv127Pressure(s,on,1000000000ULL,2.,captured,sent,full,
                             sent * 1000000ULL * encodeMs,gapMs * 1000000ULL);
    };
    assert(!interval(true,120,94,90,6,30));
    assert(s.pressureWindows == 1);
    // A single congested interval holds recovery but cannot reduce the rate.
    for (unsigned i = 0; i < 120; ++i)
        assert(tv117Observe(s,true,3000+i*17,15000,1,10,false,10000000) == 7500000);
    assert(!interval(true,120,118,90,6,30));  // sending at capture speed
    assert(!s.pressureWindows);
    assert(!interval(true,120,94,90,6,30));
    assert(!interval(false,120,94,90,6,30));  // opt-out
    assert(!interval(true,120,94,40,6,30));   // no persistent backlog
    assert(!interval(true,50,35,35,6,30));    // low capture FPS
    assert(!interval(true,120,94,90,19,30));  // encoder is slow
    assert(!interval(true,120,94,90,6,300));  // idle pause
    assert(!s.pressureWindows);
    assert(!interval(true,120,94,90,6,30));
    const bool signal = interval(true,120,94,90,6,30);
    assert(signal && !s.pressureWindows);
    assert(tv117Observe(s,true,5100,15000,1,10,signal,10000000) == 5500000);
    assert(!interval(true,120,94,90,6,30));   // stale interval
    assert(!s.pressureWindows);
    s = {};
    s.bps = TV117FullRate;
    for (int i = 0; i < 4; ++i) assert(!interval(true,120,94,90,6,30));
    assert(!s.pressureWindows);
    puts("PASS sustained ACK pressure, idle, slow encode, legacy 3 Mbps and stale samples");
}

int main() {
    testPresets();
    testSustainedPressure();
    testBursts();
    static_assert(std::is_trivial<TV117Rate>::value, "allocated inside a zero-filled client");
    TV117Rate s = {};
    uint64_t now = 1000;
    auto frame = [&](unsigned ms, unsigned bytes, unsigned write, unsigned wait) {
        now += ms;
        return tv117Observe(s, true, now, bytes, write, wait);
    };
    const unsigned full = 3000000;
    // Motion, small frames, a large IDR and a single late request cannot
    // trigger a step down. A late request must follow a large payload.
    for (int i = 0; i < 1000; ++i) assert(frame(18, 4500, 1, 0) == full);
    assert(frame(95, 150000, 50, 0) == full);
    assert(frame(135, 3000, 1, 100) == full); // do not count the same frame twice
    for (int i = 0; i < 20; ++i) assert(frame(90, 4000, 1, 80) == full);
    // A burst, including a delayed request and writes on two distinct frames.
    assert(frame(115, 149738, 92, 30) == full);
    assert(frame(179, 85591, 1, 93) == full);
    assert(frame(104, 107005, 1, 95) == 2500000);
    assert(frame(150, 72984, 1, 141) == 2500000);
    assert(frame(152, 71359, 1, 142) == 2500000);
    for (int i=0; i<40; ++i) {
        auto before = s.bps;
        const auto rate = frame(100, 73000, 60, 20);
        assert(rate >= 1500000 && rate <= before);
    }
    assert(s.bps == 1500000);
    // One long static pause does not authorize recovery. Require a train of
    // timely deliveries and raise quality in smaller steps than backoff.
    assert(frame(9500, 5000, 1, 0) == 1500000);
    for (int i=0; i<100; ++i) assert(frame(19, 5000, 1, 0) == 1500000);
    for (int i=0; i<700; ++i) {
        auto before = s.bps;
        auto after = frame(20, 4000, 1, 0);
        assert(after >= before && after <= before + 250000 && after <= full);
    }
    assert(s.bps==full);
    // Stable, repeated large writes with requests already queued are fine.
    for(int i=0; i<80; ++i) assert(frame(20, 80000, 2, 0)==full);
    // Two slow writes separated by a long idle gap are isolated.
    assert(frame(65, 78000, 50, 0)==full);
    assert(frame(3000, 80000, 41, 0)==full);
    assert(frame(120, 60000, 43, 0)==2500000);
    // Opt-out, old servers/clients, resize or leaving single-viewer mode.
    assert(tv117Observe(s,false,now,100000,130,100)==full);
    assert(!s.previousLarge && !s.strikeMs && !s.goodFrames);
    assert(frame(100, 64000, 1, 100)==full);
    s = {};
    assert(frame(100, 180000, 10, 110)==full);
    assert(frame(130, 60000, 1, 80)==full);
    assert(frame(110, 67000, 2, 92)==2500000);
    for (int i=0; i<80; ++i) assert(frame(120, 4000, 1, 99)==2500000);
    unsigned seed = 7;
    for (int i = 0; i < 100000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const auto before = s.bps;
        auto bps = frame(12 + seed%80, (seed>>7)%170000, (seed>>8)%47, (seed>>1)%95);
        assert(bps >= TV117Floor && bps <= full);
        assert(bps <= before + 250000 && bps + 500000 >= before);
    }
    puts("PASS H.264 rate: bounded steps, request delay, write stalls, idle, recovery and opt-out");
}
