// SPDX-License-Identifier: GPL-2.0-only
// Included after TVClientState. The existing output thread owns a client
// reference until this call returns. No pointer is posted to another queue.
// LibVNCServer registers private functions at initialization, before it
// accepts viewers. The library's exported symbol list remains unchanged.
using TV136Take = int (*)(rfbClientPtr);
using TV136Drop = void (*)(void);
static std::atomic<TV136Take> g136Take{nullptr};
static std::atomic<TV136Drop> g136Drop{nullptr};
extern "C" void tv136InstallSolo(TV136Take take,TV136Drop drop) {
    if (!take || !drop) return;
    g136Drop.store(drop,std::memory_order_relaxed);
    g136Take.store(take,std::memory_order_release);
}
static bool tv136TryHandoff(rfbClientPtr cl,uint64_t epoch,uint64_t released) {
    if (!g136Window.active() || !cl || !cl->screen || !tv114SingleViewer()) return false;
    const auto take=g136Take.load(std::memory_order_acquire);
    const auto drop=g136Drop.load(std::memory_order_relaxed);
    if (!take || !drop || pthread_mutex_trylock(&cl->sendMutex)!=0) return false;
    CVPixelBufferRef retired=nullptr;
    bool moved=false;
    if (pthread_mutex_trylock(&cl->updateMutex)==0) {
        auto *c=tvGetClientState(cl);
        if (c && cl->sock>=0 && cl->state==rfbClientRec::RFB_NORMAL && !cl->onHold && !cl->newFBSizePending &&
            cl->preferredEncoding==50 && cl->scaledScreen==cl->screen &&
            !cl->screen->scaledScreenNext && !sraRgnEmpty(cl->requestedRegion) &&
            sraRgnEmpty(cl->modifiedRegion) && sraRgnEmpty(cl->copyRegion) &&
            __atomic_load_n(&c->h264Selected,__ATOMIC_RELAXED) &&
            !__atomic_load_n(&c->h264Refresh,__ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&c->h264DecoderRecovery,__ATOMIC_ACQUIRE) &&
            pthread_mutex_trylock(&gMetalMutex)==0) {
            // Refuse even an in-progress handshake that has not run its hook.
            if (take(cl)) {
                moved=g136Window.tryOnce(epoch,released,[&](const tv136::Offer &o) {
                    const int q=gOrientationSyncEnabled ? gRotationQuad.load()&3 : 0;
                    if (q!=o.rotation || g135BackRotation!=q || !gMetalBack ||
                        gStampBack.source!=o.source || gStampBack.ready!=o.ready ||
                        gScreen!=cl->screen || !gBackBuffer || !gFrontBuffer ||
                        gWidth!=2208 || gHeight!=1242 || gNativeMode!=TV123Apple ||
                        !tv123FullViewer(q) || gViewerEpoch.load()!=epoch) return false;
                    const bool early=g136Window.duringProbe();
                    const auto now=tv115Now();
                    if (now<released || !o.fresh(now) || !tv136::available(c->h264Window,now))
                        return false;
                    // Main cannot reuse the old front until Window::close returns.
                    void *old=gFrontBuffer;
                    gFrontBuffer=gBackBuffer;
                    gBackBuffer=old;
                    retired=tv122ExchangeLocked(gFrontBuffer,now);
                    gScreen->frameBuffer=(char *)gFrontBuffer;
                    c->handoff.movedAt(o.source,now,early);
                    gPublished.fetch_add(1,std::memory_order_relaxed);
                    return true;
                });
                drop();
            }
            pthread_mutex_unlock(&gMetalMutex);
            if (moved) {
                // TVP1 retains the full request. The original output loop will
                // reserve and encode it. No extra credit, timer or write.
                sraRgnOr(cl->modifiedRegion,cl->requestedRegion);
                pthread_cond_signal(&cl->updateCond);
            }
        }
        pthread_mutex_unlock(&cl->updateMutex);
    }
    pthread_mutex_unlock(&cl->sendMutex);
    if (retired) CVPixelBufferRelease(retired);
    return moved;
}
