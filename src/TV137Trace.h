// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stdio.h>

// No scheduling inputs. Single RFB output writer per connection.
// Timestamps are sender uptime. Units on disk are microseconds.
namespace tv137 {
enum : unsigned { moved=1, cleanC=2, retry=4, key=8, slow=16, consecutive=32,
                  callback=64, drained=128, longGap=256, lateSwap=512, earlySwap=1024 };
struct Counters { uint64_t ticks,unchanged,replaced; };
struct Row {
    uint64_t frame;
    Counters counters;
    unsigned seq,flags,ready,wait,reserve,wire,encode,submit,finish,tail,write,gap;
};
inline unsigned us(uint64_t ns) {
    // Saturate intervals over ~71 minutes. Preserve the 33 ms tests in flags.
    return ns/1000>UINT32_MAX ? UINT32_MAX : (unsigned)(ns/1000);
}
inline unsigned flags(bool matched,bool clean,bool dropped,bool idr,uint64_t elapsed,
                      bool seen,bool drain,uint64_t gap,uint64_t publishAge) {
    return matched*moved | clean*cleanC | dropped*retry | idr*key |
           (elapsed>33000000ULL)*slow | seen*callback | drain*drained |
           (gap>33000000ULL)*longGap | (matched && publishAge>18000000ULL)*lateSwap;
}
struct Batch {
    // Zeroed with TVClientState. No constructors, buffers or client refs to release.
    Counters previous;
    uint64_t lastFrame;
    unsigned used,n;
    char bytes[768];
    template<class Sink> void flush(Sink sink) {
        if (n) sink(n,bytes);
        used=n=0;
    }
    template<class Sink> void append(const Row& r,uint64_t heldNs,Sink sink) {
        // 16 unsigned decimal fields, 15 commas, 1 separator and NUL at worst.
        if (sizeof(bytes)-used<177) flush(sink);
        const auto &c=r.counters;
        const bool adjacent=lastFrame && r.frame==lastFrame+1 &&
            c.ticks>=previous.ticks && c.unchanged>=previous.unchanged &&
            c.replaced>=previous.replaced;
        const auto delta=[&](uint64_t v,uint64_t old)->unsigned {
            if (!adjacent) return 0;
            return (v-old>UINT32_MAX) ? UINT32_MAX : (unsigned)(v-old);
        };
        const int added=snprintf(bytes+used,sizeof(bytes)-used,
            "%s%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
            n ? "|" : "",r.seq,r.flags | (unsigned)adjacent*consecutive,
            r.ready,r.wait,r.reserve,r.wire,r.encode,r.submit,r.finish,r.tail,
            r.write,r.gap,us(heldNs),delta(c.ticks,previous.ticks),
            delta(c.unchanged,previous.unchanged),delta(c.replaced,previous.replaced));
        if (added<=0 || (size_t)added>=sizeof(bytes)-used) {
            bytes[used]=0; lastFrame=0; return;
        }
        used+=(unsigned)added;
        ++n;
        previous=c;
        lastFrame=r.frame;
    }
};
}
