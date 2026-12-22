// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// All timestamps use the sender's monotonic clock. holdUs is a duration,
// measured from the receiver's header through decode, including scheduling and payload read.
typedef struct {
    uint64_t sampleNs, reservedNs;
    uint32_t seq, holdUs;
    bool tcp;
    uint32_t stalledBytes; // nonzero only for a sampled pre-ACK send backlog
} TV126Signal;
typedef struct {
    uint64_t moderateNs, pressureNs, lastSignalNs;
    TV126Signal queued;
} TV126Delivery;

static inline void tv126Clear(TV126Delivery *d) { memset(d, 0, sizeof(*d)); }

static inline bool tv126Recent(uint64_t now, uint64_t then, uint64_t duration) {
    return then && now >= then && now - then < duration;
}
static inline bool tv126Limited(const TV126Delivery *d, uint64_t now) {
    return tv126Recent(now, d->pressureNs, 600000000ULL);
}

// Only called after releasing the matching oldest outstanding sequence.
// A late return ACK or a slow encode without receiver delay is insufficient.
// Never infer bandwidth from an idle screen, a refresh or a corrupt sample.
static inline void tv126Observe(TV126Delivery *d, bool enabled, uint32_t seq,
                               uint64_t now, uint64_t elapsedNs, uint32_t holdUs, bool refresh) {
    if (!enabled || refresh) {
        tv126Clear(d);
        return;
    }
    if (!now || !holdUs || elapsedNs > now || elapsedNs > 2000000000ULL ||
        (uint64_t)holdUs * 1000ULL > elapsedNs + 1000000ULL) return;
    const bool severe = holdUs >= 100000 && elapsedNs >= 100000000ULL;
    const bool moderate = holdUs >= 50000 && elapsedNs >= 80000000ULL;
    if (!severe && !(moderate && tv126Recent(now, d->moderateNs, 400000000ULL))) {
        if (moderate) d->moderateNs = now;
        return;
    }
    d->moderateNs = 0;
    d->pressureNs = now;
    // Delayed ACKs often arrive in a group. Queue at most one rate signal
    // per second. A burst can still extend the temporary two-frame window.
    if (tv126Recent(now, d->lastSignalNs, 1000000000ULL)) return;
    d->lastSignalNs = now;
    d->queued.sampleNs = now;
    d->queued.reservedNs = now - elapsedNs;
    d->queued.seq = seq;
    d->queued.holdUs = holdUs;
    d->queued.tcp = false;
    d->queued.stalledBytes = 0;
}

// Copy under updateMutex. Only the writer can mutate the encoder.
static inline TV126Signal tv126Take(TV126Delivery *d, uint64_t now) {
    TV126Signal result = {0, 0, 0, 0, false, 0};
    if (tv126Recent(now, d->queued.sampleNs, 600000000ULL)) result = d->queued;
    d->queued.sampleNs = 0;
    return result;
}

// A previous local write may already have lowered the bitrate. Never
// charge its delayed feedback to a different bitrate generation.
static inline bool tv126Current(const TV126Signal *signal, uint64_t now, uint64_t changedMs) {
    return tv126Recent(now, signal->sampleNs, 600000000ULL) &&
        (!changedMs || changedMs < signal->reservedNs / 1000000ULL);
}
