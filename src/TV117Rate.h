// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "TV114Publish.h"

// One zero-initialized instance per encoder, used only under the send lock.
// No receiver clock, new protocol fields or per-frame allocations are needed.
struct TV117Rate {
    unsigned bps, goodFrames, slowFrames;
    bool previousLarge;
    uint64_t lastMs, strikeMs, changedMs, stableMs, busyMs;
};
static constexpr unsigned TV117FullRate = 3000000;
static constexpr unsigned TV117Floor = 1500000;

// The encoder can insert its own IDRs. Only postpone our periodic force
// during busy, negotiated 60 fps video. Never postpone an explicit refresh.
static inline int tv120KeySeconds(int normal, bool adaptive) {
    return normal == 4 && adaptive ? 8 : normal;
}
static inline bool tv120KeyDue(const TV117Rate &s, uint64_t nowNs, uint64_t lastNs,
                               int normal, bool adaptive, bool refresh, uint64_t waitMs) {
    const uint64_t now = nowNs / 1000000ULL;
    const bool busy = waitMs >= 50 || (s.busyMs && now >= s.busyMs && now - s.busyMs < 750);
    const int seconds = tv120KeySeconds(normal, adaptive && busy);
    return tv114NeedKey(nowNs, lastNs, seconds, refresh);
}

// 'wait' is from the end of the previous write to the arrival of this
// request. It can include reader scheduling, so only use it for a previous
// large body, never in isolation, and never count a blocked write twice.
static inline unsigned tv117Observe(TV117Rate &s, bool enabled, uint64_t now,
                                    size_t bytes, uint64_t write, uint64_t wait,
                                    bool receiverSlow = false) {
    if (!s.bps || !enabled) {
        s = {};
        s.bps = TV117FullRate;
        if (!enabled) return s.bps;
    }
    const bool gap = s.lastMs && now - s.lastMs > 600;
    const bool stalled = write >= 33;
    const bool late = !gap && s.previousLarge && wait >= 50 && wait <= 500;
    const bool large = bytes > 48u * 1024u;
    // A long write is measured locally. The second signal is a bounded
    // return delay following a large body, excluding long idle periods.
    const bool severe = receiverSlow || (large && write >= 100) ||
        (s.previousLarge && wait >= 250 && wait <= 1000 && now - s.lastMs <= 1200);
    if (receiverSlow || bytes >= 16u * 1024u || write >= 12 || wait >= 50) s.busyMs = now;
    s.previousLarge = !stalled && large;
    s.lastMs = now;
    if (gap || (s.strikeMs && now - s.strikeMs > 600)) s.strikeMs = 0;
    if (stalled || late || severe) {
        if ((s.strikeMs || severe) && (!s.changedMs || now - s.changedMs >= 500)) {
            if (s.bps > TV117Floor) {
                const unsigned step = s.strikeMs && !receiverSlow ? 500000 : 250000;
                s.bps = s.bps >= TV117Floor + step ? s.bps - step : TV117Floor;
                s.changedMs = now;
            }
            s.strikeMs = 0;
        } else if (!receiverSlow) {
            // A receiver signal inside the cooldown must not arm a
            // future second penalty for the same stalled write.
            s.strikeMs = now;
        }
    }
    // A delayed request for a small frame may be scheduling jitter. Require
    // >= 90% timely arrivals, >= 30 timely frames and >= 2 s of traffic.
    // Serious pressure still invalidates the entire recovery interval.
    if (s.bps == TV117FullRate || gap || stalled || late || severe || write > 12 || wait >= 150) {
        s.goodFrames = s.slowFrames = 0;
        s.stableMs = 0;
    } else {
        if (!s.goodFrames && !s.slowFrames) s.stableMs = now;
        const bool timely = wait <= 33;
        if (timely) ++s.goodFrames;
        else ++s.slowFrames;
        const bool enough = now - s.stableMs >= 2000 && s.goodFrames + s.slowFrames >= 30;
        if (enough && s.slowFrames > s.goodFrames / 9) {
            s.goodFrames = s.slowFrames = 0;
            s.stableMs = 0;
        } else if (enough && timely && s.goodFrames >= 30) {
            s.bps += 250000;
            s.changedMs = now;
            s.goodFrames = s.slowFrames = 0;
            s.stableMs = 0;
        }
    }
    return s.bps;
}
