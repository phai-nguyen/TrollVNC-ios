// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV117Rate.h"
#include <cassert>
#include <cstdio>
#include <type_traits>

int main() {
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
