// SPDX-License-Identifier: GPL-2.0-only
// Caller owns updateMutex. Never create content or synthesize a client
// request. Reopen only the existing full-screen TVP1 subscription.
static bool tv122Wake(rfbClientPtr cl, TV115Window *w, uint64_t now, int64_t sendBytes) {
    if (!w || !w->offered || !tv115Allowed() || cl->preferredEncoding != 50 ||
        cl->newFBSizePending || cl->scaledScreen != cl->screen || w->count ||
        !sraRgnEmpty(cl->requestedRegion) || !tv122Due(&w->push,now) || sendBytes != 0)
        return false;
    sraRegionPtr all = sraRgnCreateRect(0,0,cl->screen->width,cl->screen->height);
    if (!all) return false;
    const bool granted = tv122Grant(&w->push,now,sendBytes);
    if (granted) sraRgnOr(cl->requestedRegion,all);
    sraRgnDestroy(all);
    return granted;
}
