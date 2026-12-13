// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stddef.h>

// One zero-initialized instance per encoder, used only under the send lock.
// No receiver clock, new protocol fields or per-frame allocations are needed.
struct TV117Rate {
    unsigned bps, goodFrames, slowFrames;
    bool previousLarge;
    uint64_t lastMs, strikeMs, changedMs, stableMs;
};
static constexpr unsigned TV117FullRate = 3000000;
static constexpr unsigned TV117Floor = 1500000;

// 'wait' is from the end of the previous write to the arrival of this
// request. It can include reader scheduling, so only use it for a previous
// large body, never in isolation, and never count a blocked write twice.
static inline unsigned tv117Observe(TV117Rate &s, bool enabled, uint64_t now,
                                    size_t bytes, uint64_t write, uint64_t wait) {
    if (!s.bps || !enabled) {
        s = {};
        s.bps = TV117FullRate;
        if (!enabled) return s.bps;
    }
    const bool gap = s.lastMs && now - s.lastMs > 600;
    const bool stalled = write >= 33;
    const bool late = !gap && s.previousLarge && wait >= 50 && wait <= 500;
    s.previousLarge = !stalled && bytes > 48u * 1024u;
    s.lastMs = now;
    if (gap || (s.strikeMs && now - s.strikeMs > 600)) s.strikeMs = 0;
    if (stalled || late) {
        if (s.strikeMs && (!s.changedMs || now - s.changedMs >= 500)) {
            if (s.bps > TV117Floor) {
                s.bps = s.bps >= TV117Floor + 500000 ? s.bps - 500000 : TV117Floor;
                s.changedMs = now;
            }
            s.strikeMs = 0;
        } else {
            s.strikeMs = now;
        }
    }
    // A delayed request for a small frame may be scheduling jitter. Require
    // >= 90% timely arrivals, >= 30 timely frames and >= 2 s of traffic.
    // Serious pressure still invalidates the entire recovery interval.
    if (s.bps == TV117FullRate || gap || stalled || late || write > 12 || wait >= 150) {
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
