// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <stdint.h>

// Diagnostics only. No client, data buffer, ACK, sleep, or scheduling decisions.
namespace tv142 {
struct Lost {
    uint64_t epoch,count,source,ready,tick,discard;
    int rotation;
};
struct Sent {
    uint64_t epoch,count,source,pack,writeEnd,release,frame;
    unsigned seq;
    int rotation;
};
struct Evidence {
    int64_t tick,ready,discard,pack,writeEnd,release;
};
// Single snapshot. A contending thread skips it, never spins. Equality of
// count and epoch is mandatory even when the two writes are adjacent.
class Slot {
    std::atomic_flag busy=ATOMIC_FLAG_INIT;
    Lost last{};
public:
    bool put(const Lost &x) {
        if (busy.test_and_set(std::memory_order_acquire)) return false;
        last=x;
        busy.clear(std::memory_order_release);
        return true;
    }
    bool get(Lost &copy) {
        if (busy.test_and_set(std::memory_order_acquire)) return false;
        copy=last;
        busy.clear(std::memory_order_release);
        return true;
    }
};
inline bool adjacent(const Sent &p,const Sent &q) {
    return p.frame && p.seq && q.seq && q.frame==p.frame+1 &&
        q.seq==p.seq+1 && p.epoch==q.epoch && q.count>p.count;
}
inline bool match(const Sent &p,const Sent &q,const Lost &d,Evidence &e) {
    if (!adjacent(p,q) || q.count-p.count!=1 || d.epoch!=p.epoch || d.count!=q.count ||
        (d.rotation!=1 && d.rotation!=3) || p.rotation!=d.rotation || q.rotation!=d.rotation ||
        !p.source || !(p.source<d.source && d.source<=d.ready && d.ready<=d.tick &&
          d.tick<=d.discard && d.tick<=q.source && d.discard<=q.pack) ||
        !(p.source<=p.pack && p.pack<=p.writeEnd && p.writeEnd<=p.release &&
          p.release<=q.pack && q.source<=q.pack && q.pack<=q.writeEnd && q.writeEnd<=q.release) ||
        q.release>INT64_MAX) return false;
    auto delta=[&](uint64_t t){return (int64_t)t-(int64_t)d.source;};
    e={delta(d.tick),delta(d.ready),delta(d.discard),delta(p.pack),delta(p.writeEnd),delta(p.release)};
    return true;
}
}

namespace tv142 {
// Capture thread records tick starts from the original clock. Writer takes
// one bounded snapshot after release. Gaps caused by contention invalidate
// the interval rather than being interpreted as a slow display refresh.
struct TickSample { uint64_t serial,start,marked; };
struct Onset { uint64_t firstDelay,remaining,longest,check; unsigned count; };
class Ticks {
    static constexpr unsigned size=32;
    TickSample buffer[size]{};
    uint64_t serial=0;  // only the capture thread accesses this counter
    uint64_t stored=0;  // protected by busy
    std::atomic_flag busy=ATOMIC_FLAG_INIT;
public:
    void tick(uint64_t start) {
        ++serial;
        if (busy.test_and_set(std::memory_order_acquire)) return;
        stored=serial;
        buffer[serial%size]={serial,start,0};
        busy.clear(std::memory_order_release);
    }
    void changed(uint64_t start,uint64_t marked) {
        if (busy.test_and_set(std::memory_order_acquire)) return;
        auto &item=buffer[serial%size];
        if (stored==serial && item.start==start) item.marked=marked;
        busy.clear(std::memory_order_release);
    }
    bool measure(uint64_t dispatched,uint64_t first,Onset &out) {
        if (!dispatched || first<dispatched || busy.test_and_set(std::memory_order_acquire))
            return false;
        TickSample copy[size];
        for (unsigned i=0;i<size;i++) copy[i]=buffer[i];
        const auto head=stored;
        busy.clear(std::memory_order_release);
        bool found=false;
        uint64_t next=first;
        Onset v{};
        for (unsigned i=0;i<size && i<head;i++) {
            const auto &t=copy[(head-i)%size];
            if (t.serial!=head-i || !t.start) return false;
            if (!found) {
                if (t.start>first) continue;
                if (t.start!=first || t.marked<first) return false;
                found=true;
                v.check=t.marked-first;
            } else {
                if (t.start>=next) return false;
                if (t.start<dispatched) {
                    v.firstDelay=next-dispatched;
                    v.remaining=first-next;
                    out=v;
                    return true;
                }
                if (t.marked) return false;
                if (next-t.start>v.longest) v.longest=next-t.start;
            }
            ++v.count;
            next=t.start;
        }
        return false;
    }
};
}
