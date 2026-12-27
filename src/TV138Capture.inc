// SPDX-License-Identifier: GPL-2.0-only
// Main only. The back slot stays untouched while checking the dirty
// counter and rendering to a separate surface. No client is retained.
static uint64_t g138RenderBoundary=0;
void tv138RenderBoundary(bool alreadyOpen) {
    if (alreadyOpen) g136Window.rendering();
    if (gPublish.pending) g138RenderBoundary=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
bool tv138Open(bool early) {
    const auto epoch=gViewerEpoch.load();
    if (!TV136_HANDOFF || !gPublish.valid(epoch) || !gMetalBack ||
        gNativeMode!=TV123Apple || gWidth!=2208 || gHeight!=1242) return false;
    const int q=gOrientationSyncEnabled ? gRotationQuad.load()&3 : 0;
    if (early && (!TV138_EARLY || !tv122DirectCapture())) return false;
    return q==g135BackRotation && tv123FullViewer(q) &&
        g136Window.open({epoch,gStampBack.source,gStampBack.ready,gTickStart,q},
                        clock_gettime_nsec_np(CLOCK_UPTIME_RAW),early);
}
void tv136EndRender(void) {
    if (g136Window.close()) {
        gPublishWake.cancel();
        gPublish.complete();
    }
}
