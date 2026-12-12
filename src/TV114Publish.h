// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

// Main queue only. The pixels stay in the existing back buffer. A retry never
// owns a pointer to a client or to pixels, and can only publish the latest offer.
struct TV114Publish {
    uint64_t epoch = 0;
    bool pending = false, timer = false;
    unsigned delayMs = 2;

    bool invalidate() {
        const bool hadFrame = pending;
        pending = false;
        return hadFrame;
    }
    void offer(uint64_t generation) {
        epoch = generation;
        pending = true;
    }
    bool valid(uint64_t generation) const { return pending && epoch == generation; }
    unsigned retry() {
        if (!pending || timer) return 0;
        timer = true;
        unsigned ms = delayMs;
        if (delayMs < 8) delayMs *= 2;
        return ms;
    }
    void complete() {
        pending = false;
        delayMs = 2;
        // A previously scheduled timer must still consume its ticket.
    }
};

static inline int tv114KeySeconds(int fps, bool lowDelay) {
    return (fps >= 60 && lowDelay) ? 4 : 2;
}

static inline bool tv114NeedKey(uint64_t now, uint64_t last, int seconds, bool refresh) {
    return refresh || !last || now - last >= (uint64_t)seconds * 1000000000ULL;
}
