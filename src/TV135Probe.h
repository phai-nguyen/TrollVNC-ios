// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <atomic>

// Diagnostics only. No buffer, mutex, client or swap permission is shared.
namespace tv135 {
constexpr uint64_t ms = 1000000ULL;
constexpr uint64_t tickNs = 1000000000ULL/60;
struct Shadow {
    unsigned replaced=0, invalid=0, inside=0, le18=0, le19=0, le20=0;
    // The writer reports a monotonic timestamp just after dropping sendMutex.
    // A notification delay is simulated, never inserted into the capture path.
    void observe(uint64_t source,uint64_t ready,uint64_t tick,uint64_t overwrite,
                 uint64_t released,uint64_t delay,bool sameView) {
        replaced++;
        if (!sameView || !source || ready<source || tick<ready || overwrite<tick) {
            ++invalid;
            return;
        }
        if (released<tick || released>overwrite) return;
        ++inside;
        if (delay>overwrite-released) return;
        const auto age=released+delay-source;
        le18+=age<=18*ms;
        le19+=age<=19*ms;
        le20+=age<=20*ms;
    }
};
struct Release {
    std::atomic<uint64_t> last{0};
    void note(uint64_t now) {
        // Only the one active low-delay writer contributes. A stale generation
        // cannot move this timestamp backwards after a rapid reconnect.
        auto prev=last.load(std::memory_order_relaxed);
        if (now>prev) last.compare_exchange_strong(prev,now,std::memory_order_relaxed);
    }
};
struct Span {
    uint64_t epoch=0,start=0,submit=0,finish=0,write=0;
    unsigned drains=0;
    bool valid=false;
};
struct Batch {
    uint64_t epoch=0,first=0,held=0,submit=0,finish=0,write=0,maximum=0;
    unsigned count=0,over=0,drains=0;
    bool add(const Span& v, uint64_t epochNow,uint64_t end) {
        if (!v.valid || !v.start || v.epoch!=epochNow || end<v.start) {
            *this={}; return false;
        }
        if (!count || epoch!=epochNow || end<first || end-first>4000*ms) {
            *this={};epoch=epochNow;first=end;
        }
        const auto elapsed=end-v.start;
        held+=elapsed;
        if(elapsed>maximum) maximum=elapsed;
        over+=elapsed>tickNs;
        submit+=v.submit; finish+=v.finish; write+=v.write; drains+=v.drains;
        return ++count==120;
    }
};
}
