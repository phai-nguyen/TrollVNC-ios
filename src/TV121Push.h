// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>

// TVP1 is a subscription to changed, full-screen H.264 updates. Only retain
// timestamps here. When full, RFB's dirty region coalesces newer captures
// *before* encoding. Never drop an encoded reference picture.
#define TV121_PUSH_TAG 0xd4505331u
enum { TV121MaxPending = 3 };
typedef struct {
    bool offered, running;
    uint32_t last;
    unsigned head, pending;
    uint64_t reservedNs[TV121MaxPending];
    uint64_t resumedNs;
} TV121Push;

static inline void tv121Stop(TV121Push *s) {
    s->running = false;
    s->head = s->pending = 0;
    s->resumedNs = 0;
    // Keep the sequence across resize, Raw, refresh and re-negotiation.
}

static inline bool tv121Reserve(TV121Push *s, bool eligible, bool fullRequest, uint64_t now) {
    if (!s->offered || !eligible || (!s->running && !fullRequest)) {
        tv121Stop(s);
        return false;
    }
    if (s->pending >= TV121MaxPending) return false;
    s->running = true;
    s->reservedNs[(s->head + s->pending) % TV121MaxPending] = now;
    ++s->pending;
    ++s->last;
    return true;
}

// A reliable ordered stream only releases the oldest one. Old acknowledgments
// in flight across a resize cannot extend a subsequent subscription.
static inline bool tv121Release(TV121Push *s, uint32_t seq, uint64_t now, uint64_t *elapsed) {
    if (!s->running || !s->pending || seq != (uint32_t)(s->last - s->pending + 1u)) return false;
    const uint64_t start = s->reservedNs[s->head];
    *elapsed = now >= start ? now - start : 0;
    if (s->pending == TV121MaxPending) s->resumedNs = now;
    s->head = (s->head + 1u) % TV121MaxPending;
    --s->pending;
    return true;
}

static inline uint32_t tv121Read32(const uint8_t *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}
