// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "TV126Delivery.h"

// TVP1 is a subscription to changed, full-screen H.264 updates. Only retain
// timestamps here. When full, RFB's dirty region coalesces newer captures
// *before* encoding. Never drop an encoded reference picture.
#define TV121_PUSH_TAG 0xd4505331u
enum { TV121MaxPending = 3, TV122Slots = 4 };
typedef struct {
    bool offered, running;
    uint32_t last;
    unsigned head, pending;
    uint64_t reservedNs[TV122Slots];
    uint64_t writeNs[TV122Slots]; // before rfbWriteExact, indexed by seq mod 4
    struct {
        uint64_t sampleNs, total, pressureNs;
    } link;
    uint64_t lastExtraNs;
    bool extra, draining, refreshDue;
    uint64_t resumedNs;
    TV126Delivery delivery;
    bool blocked;
} TV121Push;

static inline void tv121Stop(TV121Push *s) {
    s->running = s->blocked = false;
    tv126Clear(&s->delivery);
    memset(&s->link, 0, sizeof(s->link));
    memset(s->writeNs, 0, sizeof(s->writeNs));
    s->head = s->pending = 0;
    s->resumedNs = s->lastExtraNs = 0;
    s->extra = s->draining = s->refreshDue = false;
    // Keep the sequence across resize, Raw, refresh and re-negotiation.
}

// All samples belong to the matching authenticated TVP1 ACK under updateMutex.
// Subtract service time before using ACK delay. Never interpret bytes observed
// right after an ordinary write as congestion. With fixed bitrate, gate only.
static inline bool tv129Limited(const TV121Push *s, uint64_t now) {
    return tv126Limited(&s->delivery, now) || tv126Recent(now,s->link.pressureNs,400000000ULL);
}

static inline bool tv129Feedback(TV121Push *s, bool adaptive, uint32_t seq, uint64_t now,
                                uint64_t elapsed, uint32_t holdUs, uint64_t writeNs,
                                uint32_t bytes, uint32_t srtt, uint64_t total) {
    const bool loss = tv126Recent(now,s->link.sampleNs,500000000ULL) &&
        total >= s->link.total && total - s->link.total >= 1024;
    s->link.sampleNs=now;
    s->link.total=total;
    if (!s->running || !writeNs || elapsed>now || writeNs<now-elapsed || writeNs>now ||
        now-writeNs<80000000ULL || now-writeNs>2000000000ULL || !holdUs ||
        (uint64_t)holdUs*1000ULL>now-writeNs+1000000ULL || bytes<32768 ||
        (srtt<30 && !loss)) return false;
    s->link.pressureNs=now;
    TV126Delivery *d=&s->delivery;
    if (adaptive && !tv126Recent(now,d->lastSignalNs,1000000000ULL)) {
        d->lastSignalNs=now;
        d->queued.sampleNs=now;
        d->queued.reservedNs=now-elapsed;
        d->queued.seq=seq;
        d->queued.holdUs=holdUs;
        d->queued.tcp=true;
    }
    return true;
}

// A changed frame may wake a stalled subscription once. The oldest frame
// must be late and the newest must have had time to leave the device.
// No growing credit on an idle screen, congested TCP stream or ACK drought.
static inline bool tv122Due(const TV121Push *s, uint64_t now) {
    if (!s->running || !s->offered || s->pending != TV121MaxPending ||
        s->extra || s->draining || tv129Limited(s, now)) return false;
    const uint64_t first = s->reservedNs[s->head];
    const uint64_t last = s->reservedNs[(s->head + s->pending - 1) % TV122Slots];
    return now >= last && last >= first && now-last >= 25000000ULL &&
           now-first >= 80000000ULL && now-first <= 350000000ULL &&
           (!s->lastExtraNs || (now >= s->lastExtraNs && now-s->lastExtraNs >= 500000000ULL));
}

static inline bool tv122Grant(TV121Push *s, uint64_t now, int64_t sendBytes) {
    if (sendBytes != 0 || !tv122Due(s,now)) return false;
    s->extra = true;
    s->lastExtraNs = now;
    return true;
}

static inline bool tv121Reserve(TV121Push *s, bool eligible, bool fullRequest, uint64_t now) {
    if (!s->offered || !eligible || (!s->running && !fullRequest)) {
        tv121Stop(s);
        return false;
    }
    if (s->pending >= TV122Slots || (s->pending >= TV121MaxPending && !s->extra)) return false;
    if (s->pending == TV121MaxPending) {
        s->draining = true;
        s->resumedNs = 0; // no real feedback arrived to end this pause
    }
    s->extra = false;
    s->running = true;
    s->reservedNs[(s->head + s->pending) % TV122Slots] = now;
    ++s->pending;
    ++s->last;
    s->writeNs[s->last % TV122Slots] = 0;
    return true;
}

// A reliable ordered stream only releases the oldest one. Old acknowledgments
// in flight across a resize cannot extend a subsequent subscription.
static inline bool tv121Release(TV121Push *s, uint32_t seq, uint64_t now, uint64_t *elapsed) {
    if (!s->running || !s->pending || seq != (uint32_t)(s->last - s->pending + 1u)) return false;
    const uint64_t start = s->reservedNs[s->head];
    *elapsed = now >= start ? now - start : 0;
    s->extra = false; // a real ACK can race the optional fourth reservation
    if (s->pending == TV121MaxPending) {
        s->resumedNs = now;
        s->draining = false;
    }
    s->head = (s->head + 1u) % TV122Slots;
    --s->pending;
    return true;
}

static inline uint32_t tv121Read32(const uint8_t *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}
