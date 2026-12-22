// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "TV114Publish.h"

// One zero-initialized instance per encoder, used only under the send lock.
// No receiver clock, new protocol fields or per-frame allocations are needed.
struct TV117Rate {
    unsigned bps, goodFrames, slowFrames, pressureWindows;
    bool previousLarge;
    uint64_t lastMs, strikeMs, changedMs, stableMs, busyMs;
    uint64_t delayedAckMs, jitterMs, smallStallMs;
};
static constexpr unsigned TV117FullRate = 3000000;
static constexpr unsigned TV117Floor = 1500000;

// The preference is in decimal Mbps. Never pass an arbitrary preference
// value to VideoToolbox. Older installations start at the original 3 Mbps.
static inline unsigned tv127SelectedRate(double mbps) {
    return mbps == 5 ? 5000000U : mbps == 10 ? 10000000U : TV117FullRate;
}

// Small, consistently late frames can fill the ACK window without any
// single receiver hold reaching 50 ms. Require two active intervals at
// one rate, a fast encoder and sustained loss of throughput vs. capture.
static inline bool tv127Pressure(TV117Rate &s, bool active, uint64_t startNs, double seconds,
                                 uint64_t captured, uint64_t sent, uint64_t full,
                                 uint64_t encodeNs, uint64_t longestGapNs) {
    const bool congested = active && s.bps > TV117FullRate && s.changedMs <= startNs / 1000000ULL &&
        seconds >= 2.0 && seconds <= 2.5 && captured >= seconds * 45 && sent &&
        sent < captured * 0.88 && full * 10 >= sent * 7 && encodeNs <= sent * 15000000ULL &&
        longestGapNs < 250000000ULL;
    s.pressureWindows = congested ? s.pressureWindows + 1 : 0;
    if (s.pressureWindows < 2) return false;
    s.pressureWindows = 0;
    return true;
}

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

// Share the high-rate step between pre-encode and post-write decisions.
static inline unsigned tv131Step(unsigned bps) {
    const unsigned next = (bps * 3U / 1000000U) * 250000U;
    return next > TV117FullRate ? next : TV117FullRate;
}

// Only the writer can change the encoder. This path is for confirmed
// stagnant queues at high rates. Keep lower presets on normal feedback.
static inline unsigned tv131Backoff(TV117Rate &s, uint64_t now, bool small = false) {
    if (s.bps <= TV117FullRate || (s.changedMs && (now < s.changedMs || now-s.changedMs < 500)))
        return s.bps;
    s.changedMs = s.busyMs = now;
    if (small) s.smallStallMs = s.jitterMs = now;
    s.stableMs = s.strikeMs = 0;
    s.pressureWindows = s.goodFrames = s.slowFrames = 0;
    s.previousLarge = false;
    s.bps = tv131Step(s.bps);
    return s.bps;
}

// 'wait' is from the end of the previous write to the arrival of this
// request. It can include reader scheduling, so only use it for a previous
// large body, never in isolation, and never count a blocked write twice.
static inline unsigned tv117Observe(TV117Rate &s, bool enabled, uint64_t now,
                                    size_t bytes, uint64_t write, uint64_t wait,
                                    bool receiverSlow = false, unsigned ceiling = TV117FullRate,
                                    bool pushing = false, bool limited = false) {
    if (!s.bps || s.bps > ceiling || !enabled) {
        s = {};
        s.bps = ceiling;
        if (!enabled) return s.bps;
    }
    const bool gap = s.lastMs && now - s.lastMs > 600;
    // Long ACK waits alone are not proof of lost bandwidth. Two
    // within 2 s indicate jitter: recover in smaller steps for 6 s.
    // Neither event lowers bitrate or grants another frame.
    if (!pushing || gap) s.delayedAckMs = s.jitterMs = 0;
    else if (wait >= 80 && wait <= 500) {
        if (s.delayedAckMs && now > s.delayedAckMs && now-s.delayedAckMs <= 2000)
            s.jitterMs = now;
        s.delayedAckMs = now;
    }
    const bool stalled = write >= 33;
    // TVP1 can have several writes in flight. Its oldest ACK does not
    // necessarily describe the preceding write. Only use matched samples
    // for backoff, but still count long waits against recovery.
    const bool prior = !pushing && s.previousLarge;
    const bool late = !gap && prior && wait >= 50 && wait <= 500;
    const bool large = bytes > 48u * 1024u;
    // A long write is measured locally. The second signal is a bounded
    // return delay following a large body, excluding long idle periods.
    const bool severe = receiverSlow || (large && write >= 100) ||
        (prior && wait >= 250 && wait <= 1000 && now - s.lastMs <= 1200);
    if (receiverSlow || bytes >= 16u * 1024u || write >= 12 || wait >= 50) s.busyMs = now;
    s.previousLarge = !pushing && !stalled && large;
    s.lastMs = now;
    if (gap || (s.strikeMs && now - s.strikeMs > 600)) s.strikeMs = 0;
    if (stalled || late || severe) {
        if ((s.strikeMs || severe) && (!s.changedMs || now - s.changedMs >= 500)) {
            if (s.bps > TV117Floor) {
                if (s.bps > TV117FullRate) {
                    // Keep 75%, rounded down to a 250 kbps step. From
                    // 3 Mbps down use the original conservative steps.
                    s.bps = tv131Step(s.bps);
                } else {
                    const unsigned step = s.strikeMs && !receiverSlow ? 500000 : 250000;
                    s.bps = s.bps >= TV117Floor + step ? s.bps - step : TV117Floor;
                }
                s.pressureWindows = 0;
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
    // After a confirmed small TCP stall, wait one second before counting
    // the normal two seconds of stable traffic. Reuse the gentle rise tier.
    const bool hold = pushing && s.smallStallMs && now >= s.smallStallMs && now-s.smallStallMs < 1000;
    if (s.bps == ceiling || (pushing && limited) || hold || s.pressureWindows || gap || stalled || late || severe || write > 12 ||
        wait >= (pushing ? 80u : 150u)) {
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
            const bool jitter = s.jitterMs && now >= s.jitterMs && now-s.jitterMs < 6000;
            s.bps += s.bps >= TV117FullRate && !jitter ? 500000U : 250000U;
            if (s.bps > ceiling) s.bps = ceiling;
            s.changedMs = now;
            s.goodFrames = s.slowFrames = 0;
            s.stableMs = 0;
        }
    }
    return s.bps;
}
