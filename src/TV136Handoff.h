// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <mutex>
#include <stdint.h>
#include "TV115Window.h"

#ifndef TV136_HANDOFF
#define TV136_HANDOFF 1
#endif

namespace tv136 {
constexpr uint64_t ageLimitNs = 19000000ULL;
struct Offer {
    uint64_t epoch, source, ready, tick;
    int rotation;
    bool fresh(uint64_t now) const {
        return (rotation==1 || rotation==3) && source && source<=ready &&
               ready<=tick && tick<=now && now-source<=ageLimitNs;
    }
};

// A request already exists. Do not extend the ACK window or reopen it.
inline bool available(const TV115Window &w, uint64_t now) {
    const auto &p=w.push;
    return w.offered && w.pushing && !w.count && p.offered && p.running &&
        !p.blocked && !p.extra && !p.draining && !p.refreshDue &&
        p.pending<TV121MaxPending && !tv129Limited(&p,now);
}

// Main lends just the completed pair while Core Animation is writing to a
// separate surface. The lock is never held around the render or an RFB wait.
// A stale active hint is harmless: the release must belong to the live tick.
class Window {
    std::mutex lock;
    std::atomic<bool> hint{false};
    Offer offer{};
    bool consumed=false;
public:
    bool open(Offer next,uint64_t now) {
        if (!TV136_HANDOFF || !next.fresh(now)) return false;
        std::lock_guard<std::mutex> guard(lock);
        if (hint.load(std::memory_order_relaxed)) return false;
        offer=next;
        consumed=false;
        hint.store(true,std::memory_order_release);
        return true;
    }
    bool active() const { return hint.load(std::memory_order_acquire); }

    // The writer already owns send, update and Metal via trylock.
    // Check the real clock again at the swap, not just at unlock.
    template<class F> bool tryOnce(uint64_t epoch,uint64_t released,F swap) {
        if (!active()) return false;
        std::unique_lock<std::mutex> guard(lock,std::try_to_lock);
        if (!guard.owns_lock() || !active() || consumed || epoch!=offer.epoch ||
            !offer.fresh(released)) return false;
        consumed=swap(offer);
        return consumed;
    }
    bool close() {
        std::lock_guard<std::mutex> guard(lock);
        hint.store(false,std::memory_order_release);
        const bool done=consumed;
        consumed=false;
        offer={};
        return done;
    }
};

// Per connection, zero-initialized with TVClientState. Pair a swap to the
// first successful write of that exact capture. All times are on A11.
struct Metrics {
    uint64_t target,previous,peakAge;
    unsigned moved,written,reordered,count,over33,hist[102];
    void movedAt(uint64_t source,uint64_t now) {
        target=source;
        ++moved;
        const uint64_t age=now-source;
        if (age>peakAge) peakAge=age;
    }
    void sent(uint64_t source,uint64_t wire) {
        if (!source || wire<source) return;
        if (previous && source<previous) ++reordered;
        previous=source;
        if (target && source>=target) {
            if (source==target) ++written;
            target=0;
        }
        const uint64_t elapsed=wire-source;
        ++count;
        over33+=elapsed>33000000ULL;
        const uint64_t bucket=elapsed/1000000ULL + (elapsed%1000000ULL!=0);
        ++hist[bucket>100 ? 101 : bucket];
    }
    unsigned p95() const {
        if (!count) return 0;
        uint64_t n=0;
        for (unsigned i=0;i<=100;++i) {
            n+=hist[i];
            if (100*n>=95ULL*count) return i;
        }
        return 101; // overflow
    }
};
}
