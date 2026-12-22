// SPDX-License-Identifier: GPL-2.0-only
// Authenticated full-frame requests arm TVW2 or, with explicit TVP1
// negotiation, a bounded subscription. All state transitions use updateMutex.
#ifdef __cplusplus
extern "C" {
#endif
// Called once per SetEncodings while holding updateMutex, even on opt-out.
void tv115Offer(rfbClientPtr cl, int enabled) {
    TV115Window *w = tv115ForClient(cl);
    if (!w) return;
    tv121Stop(&w->push);
    w->push.offered = (enabled & 7) == 7;
    w->offered = (enabled & 1) != 0;
    __atomic_store_n(&w->sourceOffered,w->offered && (enabled & 2) != 0,__ATOMIC_RELAXED);
    if (!w->sourceOffered) tv119OnMarker(cl,0);
    w->count = 0;
}
// Called only by the authenticated normal-message parser. Ignore labels
// unless both the H.264 window and the optional source tag were offered.
int tv119ReadMarker(rfbClientPtr cl) {
    TV115Window *w = tv115ForClient(cl);
    uint8_t body[7];
    uint32_t token;
    if (!w || !w->sourceOffered || rfbReadExact(cl,(char *)body,sizeof(body)) <= 0 ||
        !tv119DecodeSource(body,&token)) return 0;
    tv119OnMarker(cl,token);
    return 1;
}
void tv115Arrived(rfbClientPtr cl) {
    TV115Window *w = tv115ForClient(cl);
    if (!w) return;
    ++w->incoming.id;
    w->incoming.receivedNs = tv115Now();
}
// Under updateMutex, before LibVNCServer ORs the requested regions.
void tv115Requested(rfbClientPtr cl, const rfbFramebufferUpdateRequestMsg *request, int empty) {
    TV115Window *w = tv115ForClient(cl);
    if (!w) return;
    const bool full = w->offered && cl->preferredEncoding == 50 && tv115Allowed() &&
        !cl->newFBSizePending && cl->scaledScreen == cl->screen &&
        !request->x && !request->y && request->w == cl->screen->width &&
        request->h == cl->screen->height;
    tv115Record(w, full, request->incremental != 0, empty != 0);
}
// Also called with eligible=0 when resizing, changing mode or sending Raw.
int tv115Consume(rfbClientPtr cl, int eligible) {
    TV115Window *w = tv115ForClient(cl);
    if (!w) return 0;
    const bool ok = eligible && w->offered && tv115Allowed();
    const uint64_t now = w->push.offered ? tv115Now() : 0;
    w->pushing = tv121Reserve(&w->push, ok, w->count == 1, now);
    if (w->pushing) {
        w->tagged = w->sourceTagged = true;
        w->active.id = w->push.last;
        w->active.receivedNs = now;
        w->count = 0;
        w->depth = w->push.pending;
        w->resumedNs = w->push.resumedNs;
        w->push.resumedNs = 0;
        // Honor a request already issued, including a raced extra grant.
        // Only withhold future credits. Never reject an encoded picture.
        if (!tv126Enabled(cl)) tv126Clear(&w->push.delivery);
        w->signal = tv126Take(&w->push.delivery, now);
        w->pendingLimit = tv129Limited(&w->push, now) ? 2 : TV121MaxPending;
        w->carried = w->depth < w->pendingLimit;
        w->push.blocked = !w->carried;
        return w->carried;
    }
    return tv115Take(w, ok);
}

// The parser reads the entire packet before taking updateMutex. A late ACK
// after reset is consumed but grants nothing. 2 requests a decoder refresh.
int tv121Feedback(rfbClientPtr cl, const uint8_t body[11]) {
    TV115Window *w = tv115ForClient(cl);
    if (!w || body[0] != 'P' || body[1] != '1' || body[2] > 1) return -1;
    if (!w->push.offered) return w->push.last ? 0 : -1;
    const uint32_t seq = tv121Read32(body + 3);
    uint64_t elapsed = 0;
    const uint64_t now = tv115Now();
    if (!tv121Release(&w->push, seq, now, &elapsed)) return 0;
    const uint32_t holdUs = tv121Read32(body + 7);
    tv130Observe(&w->push, tv126Enabled(cl), seq, now, elapsed, holdUs,
                 body[2] != 0 || w->push.refreshDue);
    if (body[2] || w->push.refreshDue) {
        w->push.link.pressureNs = 0;
        w->push.stall.confirmedNs = 0;
    }
    tv121OnFeedback(cl, seq, now, elapsed, holdUs, w->push.pending, body[2] != 0);
    // After an extra frame, drain below the normal limit before waking
    // the sender. Keep an explicit refresh even if that ACK is deferred.
    w->push.refreshDue |= body[2] != 0;
    const unsigned limit = tv129Limited(&w->push, now) ? 2 : TV121MaxPending;
    if (w->push.pending >= limit) {
        w->push.blocked = true;
        w->push.resumedNs = 0;
        return 0;
    }
    if (w->push.blocked) w->push.resumedNs = now;
    w->push.blocked = false;
    const int result = w->push.refreshDue ? 2 : 1;
    w->push.refreshDue = false;
    return result;
}

// Raw fallback BEFORE writing the first H.264 byte must end the subscription.
int tv121Cancel(rfbClientPtr cl) {
    TV115Window *w = tv115ForClient(cl);
    if (!w || !w->push.running) return 0;
    tv121Stop(&w->push);
    return 1;
}
#ifdef __cplusplus
}
#endif
