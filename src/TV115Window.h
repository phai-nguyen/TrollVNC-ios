// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "TV121Push.h"

// Private opt-in pseudo-encoding. A tagged update is exactly [TVW2, Open H.264].
// The first rectangle has no body. Its first 8 bytes are two network-order u32s.
#define TV115_TAG 0xd4565732u
#define TV119_SOURCE_TAG 0xd4535231u
typedef struct {
    uint32_t id;
    uint64_t receivedNs;
} TV115Request;

typedef struct {
    TV115Request incoming;            // input thread, counts all complete RFB requests
    bool offered;                     // offered, queued and count protected by updateMutex
    TV115Request queued[2];
    unsigned count;
    TV115Request active;              // output thread only, through the end of the write
    bool tagged, carried;
    bool sourceOffered; // input thread and updateMutex
    bool sourceTagged;  // current output only
    TV121Push push;    // updateMutex only
    bool pushing;      // immutable send snapshot until the next consume
    unsigned depth;
    uint64_t resumedNs;
    TV126Signal signal;
    unsigned pendingLimit;
} TV115Window;

static inline void tv115Record(TV115Window *w, bool full, bool incremental, bool regionEmpty) {
    if (!full || !w->offered) {
        w->count = 0;
        return;
    }
    // A refresh replaces pending incrementals. Never upgrade an earlier partial
    // request to a second full request. The library still owns the region.
    if (regionEmpty || !incremental) w->count = 0;
    if (!regionEmpty && incremental && !w->count) return;
    if (w->count < 2) w->queued[w->count++] = w->incoming;
    else w->queued[1] = w->incoming; // coalesce surplus, keep oldest first
}

static inline bool tv115Take(TV115Window *w, bool eligible) {
    w->tagged = eligible && w->offered && w->count != 0;
    w->sourceTagged = w->tagged && w->sourceOffered;
    w->carried = w->tagged && w->count == 2;
    if (w->tagged) w->active = w->queued[0];
    if (w->carried) w->queued[0] = w->queued[1];
    w->count = w->carried ? 1u : 0u;
    return w->carried;
}

static inline void tv115BE32(uint8_t *p, uint32_t n) {
    p[0] = (uint8_t)(n >> 24); p[1] = (uint8_t)(n >> 16);
    p[2] = (uint8_t)(n >> 8);  p[3] = (uint8_t)n;
}

// Build a new prefix off to the side. Never mutate the original Raw fallback.
static inline bool tv115Prefix(const TV115Window *w, const void *source, size_t size,
                               uint64_t nowNs, uint8_t out[16], uint32_t *serviceUs) {
    const uint8_t *p = (const uint8_t *)source;
    if (!w->tagged || size != 4 || p[0] || p[2] || p[3] != 1 ||
        nowNs < w->active.receivedNs) return false;
    const uint64_t elapsed = (nowNs - w->active.receivedNs) / 1000;
    *serviceUs = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
    memcpy(out, p, 4);
    out[3] = 2;
    tv115BE32(out + 4, w->active.id);
    tv115BE32(out + 8, *serviceUs);
    tv115BE32(out + 12, w->pushing ? TV121_PUSH_TAG : (w->sourceTagged ? TV119_SOURCE_TAG : TV115_TAG));
    return true;
}

// Header bytes are already in network order. Never touch the encoded body.
static inline bool tv130Packet(uint8_t *dst, size_t room, const uint8_t prefix[16],
                               const void *rect, size_t rectSize, const uint32_t wire[2]) {
    if (!dst || !prefix || !rect || !wire || rectSize != 12 || room != 16+12+8) return false;
    memcpy(dst, prefix, 16);
    memcpy(dst+16, rect, 12);
    memcpy(dst+28, wire, 8);
    return true;
}

// Fixed-size diagnostic record following message type 214. No coordinates,
// input injection, clipboard payload, request credits or device identifiers.
static inline bool tv119DecodeSource(const uint8_t in[7], uint32_t *token) {
    if (in[0] != 'S' || in[1] != '1' || in[2] > 1) return false;
    uint32_t run = ((uint32_t)in[3] << 24) | ((uint32_t)in[4] << 16) |
                   ((uint32_t)in[5] << 8) | in[6];
    if (!run || run > 0x7fffffffu) return false;
    *token = (run << 1) | in[2];
    return true;
}
