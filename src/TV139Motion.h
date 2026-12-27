// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "TVMT1.h"

// One counter per TCP connection. Count all complete TVMT1 packets, even
// cancels or ignored rotations. Neither the packet nor the handshake changes.
// Only a single contact that actually moved in framebuffer pixels qualifies.
typedef struct {
    uint64_t serial,down,pressedAt;
    uint16_t width,height;
    uint8_t mask;
    bool armed;
} TV139Contact;
typedef struct {
    uint64_t down,move,pressedAt,start;
    uint16_t width,height;
} TV139Motion;

static inline bool tv139Visit(TV139Contact *s,const TVMTFrame *next,bool changed,
                              uint64_t when,bool allowed,TV139Motion *event) {
    if (!s->serial && s->armed) s->armed=false;
    if (++s->serial==0) { s->armed=false; s->mask=0; return false; }
    const uint8_t old=s->mask;
    s->mask=next->cancel?0:next->mask;
    if (!allowed || !when || !s->mask || (s->mask&(s->mask-1))) {
        s->armed=false; return false;
    }
    if (!old) {
        s->armed=true;
        s->pressedAt=when; s->down=s->serial;
        s->width=next->width; s->height=next->height;
        return false;
    }
    if (old!=s->mask || when<s->pressedAt || s->width!=next->width ||
        s->height!=next->height) s->armed=false;
    if (!s->armed || !changed) return false;
    s->armed=false;
    event->down=s->down; event->move=s->serial;
    event->pressedAt=s->pressedAt; event->start=when;
    event->width=s->width; event->height=s->height;
    return true;
}
