// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "TV139Motion.h"
#include <atomic>
#include <stdio.h>

#ifndef TV139_DEFER
#define TV139_DEFER 1
#endif

namespace tv139 {
constexpr uint64_t ms=1000000;
struct Mark {
    TV139Motion event;
    uint64_t dispatched,epoch;
    unsigned quality;
};

// No blocking and no client or surface retained by the capture queue.
struct Inbox {
    unsigned char busy;
    Mark value;
    bool put(Mark v) {
        if (__atomic_test_and_set(&busy,__ATOMIC_ACQUIRE)) return false;
        value=v;
        __atomic_clear(&busy,__ATOMIC_RELEASE);
        return true;
    }
    bool peek(Mark &out) {
        if (__atomic_test_and_set(&busy,__ATOMIC_ACQUIRE)) return false;
        out=value;
        __atomic_clear(&busy,__ATOMIC_RELEASE);
        return true;
    }
};
// Record only timestamps for ticks which saw a changed display. A zero
// answer means the history did not cover the interval. Never synthesize one.
struct History {
    std::atomic<uint64_t> ticks[32]{};
    std::atomic<unsigned> cursor{0};
    void changed(uint64_t t) {
        const unsigned c=cursor.load(std::memory_order_relaxed);
        ticks[c%32].store(t,std::memory_order_release);
        cursor.store(c+1,std::memory_order_release);
    }
    uint64_t first(uint64_t since,uint64_t source) const {
        unsigned c=cursor.load(std::memory_order_acquire);
        uint64_t out=0;
        for(unsigned i=0;i<32;++i) {
            const auto t=ticks[(c-1-i)%32].load(std::memory_order_acquire);
            if (t<since) return cursor.load(std::memory_order_acquire)==c ? out : 0;
            if (t<=source) out=t;
        }
        return 0;
    }
};
struct Burst {
    uint64_t current,lastSource;
    unsigned count;
    unsigned take(const Mark &m,uint64_t epoch,unsigned w,unsigned h,uint64_t source) {
        if (!m.event.move || m.epoch!=epoch || !m.event.start ||
            m.dispatched<m.event.start || source<m.dispatched ||
            source-m.dispatched>1500*ms || w!=m.event.width || h!=m.event.height) return 0;
        if (m.event.move!=current) { current=m.event.move; count=0; lastSource=0; }
        if (count>=8 || source<=lastSource) return 0;
        lastSource=source;
        return ++count;
    }
};

// A bounded, thread-local staging area for the existing two-second report.
// Fixed ASCII fields and Vietnamese UTF-8 titles only. Drain after handoff.
struct Lines {
    char row[11][640];
    unsigned used;
    template<class... Args> bool add(const char *fmt,Args... args) {
        if (!TV139_DEFER || used>=11) return false;
        const int n=snprintf(row[used],sizeof(row[used]),fmt,args...);
        if (n<0 || (size_t)n>=sizeof(row[used])) return false;
        ++used; return true;
    }
    template<class F> void drain(F sink) {
        for(unsigned i=0;i<used;++i) sink(row[i]);
        used=0;
    }
};
struct Sample {
    Mark m;
    uint64_t first,src,wire,end,enc,frame,replaced,unchanged;
    unsigned seq,n,bytes,key;
};
}
