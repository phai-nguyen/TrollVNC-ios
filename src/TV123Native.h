// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { TV123Classic=0, TV123Native=1, TV123Apple=2 };
static inline int tv123Mode(int value) {
    return value==TV123Native || value==TV123Apple ? value : TV123Classic;
}

// Match the existing tight framebuffer including its replicated right/bottom
// edges. Odd or otherwise unsupported dimensions stay on the CPU path.
static inline bool tv123Layout(size_t sw,size_t sh,size_t dw,size_t dh,int q) {
    if (!sw || !sh || q<0 || q>3 || dw>4096 || dh>4096 ||
        ((dw|dh)&1) || dw*dh>3000000) return false;
    const size_t rw=q&1 ? sh : sw, rh=q&1 ? sw : sh;
    return dw>=rw && dw-rw<=8 && dh>=rh && dh-rh<=8;
}

static inline void tv123Source(size_t sw,size_t sh,int q,size_t x,size_t y,size_t &u,size_t &v) {
    const size_t rw=q&1 ? sh : sw, rh=q&1 ? sw : sh;
    if (x>=rw) x=rw-1;
    if (y>=rh) y=rh-1;
    u=q==1 ? y : q==2 ? sw-1-x : q==3 ? sw-1-y : x;
    v=q==1 ? sh-1-x : q==2 ? sh-1-y : q==3 ? x : y;
}

// Start C only after an actual Metal frame. A temporary pool shortage can
// use the mirror without switching profiles twice or causing an IDR burst.
static inline bool tv123LowLatency(int mode,bool full,bool single,bool failed,bool direct,bool active) {
    return mode==TV123Apple && full && single && !failed && (direct || active);
}

// An explicit drop with no output did not send an incomplete reference.
// A key retry must retain the original force-IDR request. A malformed
// sample, missing callback, VT error or non-IDR result still fails closed.
static inline bool tv129Retry(bool apple, bool key, bool force, bool completed, bool callback,
                              bool statusOK, bool dropped, bool sample) {
    return apple && (!key || force) && completed && callback && statusOK && dropped && !sample;
}

static inline uint64_t tv124PTS(uint64_t nowNs, uint64_t lastUs) {
    return nowNs / 1000 > lastUs ? nowNs / 1000 : lastUs + 1;
}

// Per viewer, outside the VT session. Bound profile switches when C repeatedly
// drops both attempts. Only a change of dimensions or a new viewer resets the cap.
struct TV124Apple {
    int width, height;
    unsigned cooldown, strikes;
    unsigned sent, drops, recovered, switches;
};
static inline bool tv124Ready(TV124Apple &a, int width, int height) {
    if (a.width != width || a.height != height) {
        a.width = width;
        a.height = height;
        a.cooldown = a.strikes = 0;
    }
    return !a.cooldown && a.strikes < 2;
}
static inline void tv124Backoff(TV124Apple &a) {
    ++a.switches;
    ++a.strikes;
    a.cooldown = a.strikes == 1 ? 120 : 0;
}
static inline void tv124Sent(TV124Apple &a, bool apple, bool retried) {
    if (apple) {
        ++a.sent;
        if (retried) ++a.recovered;
    } else if (a.cooldown) {
        --a.cooldown;
    }
}

struct TV123Times {
    unsigned histogram[252], count, direct;
};
static inline void tv123Observe(TV123Times &t,uint64_t ns,bool direct) {
    unsigned bucket=ns>250000000ULL ? 251 : (unsigned)((ns+999999ULL)/1000000ULL);
    ++t.histogram[bucket];
    ++t.count;
    t.direct+=direct;
}
static inline unsigned tv123P95(const TV123Times &t) {
    unsigned left=t.count-t.count/20;
    for (unsigned i=0;i<252;++i) {
        if (t.histogram[i]>=left) return i;
        left-=t.histogram[i];
    }
    return 251;
}

// A direct buffer is available only for a single viewer. Exclude
// half-scale Metal, explicit A and the temporary baseline fallback of C.
static inline bool tv132Speed(int mode, bool direct, bool full, bool lowDelay, int fps) {
    return mode == TV123Native && direct && full && lowDelay && fps == 60;
}
static inline bool tv132Inline(bool apple, bool fastB, bool direct, bool published) {
    return (apple || fastB) && direct && published;
}

// Initial CPU frame can precede Metal readiness. Promote once. A
// temporary CPU frame or rejected property must not restart the session.
static inline bool tv132Configure(bool reset, bool fastB, bool attempted) {
    return reset || (fastB && !attempted);
}
