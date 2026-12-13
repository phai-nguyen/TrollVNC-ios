// SPDX-License-Identifier: GPL-2.0-only
// LibVNCServer callbacks. Each credit is one actual, authenticated, ordinary
// full-frame request. No frames are scheduled without a matching request.
#ifdef __cplusplus
extern "C" {
#endif
// Called once per SetEncodings while holding updateMutex, even on opt-out.
void tv115Offer(rfbClientPtr cl, int enabled) {
    TV115Window *w = tv115ForClient(cl);
    if (!w) return;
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
    return w && tv115Take(w, eligible && w->offered && tv115Allowed());
}
#ifdef __cplusplus
}
#endif
