// SPDX-License-Identifier: GPL-2.0-only
#include <arpa/inet.h>
#include <assert.h>
#include <rfb/rfb.h>
#include <rfb/rfbregion.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "../src/TV115Window.h"
#include <stdio.h>

#define TVMT_TEST_EMBEDDED
#include "test-multitouch.c"
static unsigned touchPackets;
static int offered140,body140;
unsigned tv140WaitUs(rfbClientPtr c) { (void)c;return 0; }
void tv140Timeout(rfbClientPtr c) { (void)c; }
void tv140Offer(rfbClientPtr c,int offered) { (void)c;offered140=offered; }
void tv140Stamp(rfbClientPtr c,int step) { (void)c;if (step==3) ++body140; }
int tvmtReceive(rfbClientPtr c, const uint8_t packet[TVMTSize]) {
    TVMTFrame f;
    assert(c->state==RFB_NORMAL && !c->viewOnly);
    assert(tvmtRead(packet,&f) && f.mask==5 && f.y[2]==70);
    touchPackets++;
    return 1;
}
static int resets, frames;
static int lanStarts;
#ifndef TV_LAN_EXTERNAL_TEST
void tvLANServe(rfbClientPtr client) {
    assert(client->state == RFB_NORMAL && !client->readyForSetColourMapEntries);
    assert(client->screen->authPasswdData && !client->reverseConnection);
    assert(sraRgnEmpty(client->requestedRegion));
    ++lanStarts;
    // A clipboard broadcast must not corrupt a speed test.
    rfbSendServerCutText(client->screen, "abc", 3);
}
#endif
static TV115Window window;
static bool canPipeline = true;
static uint64_t tick = 0;
static uint64_t tv115Now(void) { return tick += 1000; }
static bool tv115Allowed(void) { return canPipeline; }
static TV115Window *tv115ForClient(rfbClientPtr cl) { (void)cl; return &window; }
static bool adaptive = true;
static bool tv126Enabled(rfbClientPtr cl) { return cl && canPipeline && adaptive; }
static uint32_t marker;
static void tv119OnMarker(rfbClientPtr cl, uint32_t value) {
    (void)cl;
    marker=value;
}
static unsigned acknowledgments, refreshes;
static void tv121OnFeedback(rfbClientPtr cl, uint32_t seq, uint64_t now, uint64_t ns, uint32_t holdUs,
                            unsigned pending, bool refresh) {
    assert(cl && seq && now && ns && (holdUs == 0x010203u || holdUs == 262495u || holdUs == 4391u) && pending < TV122Slots);
    ++acknowledgments;
    if (refresh) ++refreshes;
}
#include "../src/TV115Hooks.inc"
#include "../src/TV122Wake.inc"

void tv111SetH264Selected(rfbClientPtr client, rfbBool selected) {
    (void)client;
    (void)selected;
}

int tv111H264Defer(rfbClientPtr client) {
    (void)client;
    return -1;
}

static int (*tv136LockSolo)(rfbClientPtr);
static void (*tv136UnlockSolo)(void);
void tv136InstallSolo(int (*take)(rfbClientPtr), void (*drop)(void)) {
    tv136LockSolo=take;
    tv136UnlockSolo=drop;
}
void tv136SenderReady(rfbClientPtr cl) { assert(cl); }

void tv111SenderTiming(rfbClientPtr client, uint64_t deferNs, uint64_t lockNs) {
    (void)client;
    (void)deferNs;
    (void)lockNs;
}

/* Stand in for VideoToolbox and record when the real RFB sender selects it. */
void tv106ResetH264(rfbClientPtr client) {
    (void)client;
    resets++;
}

int tv106WriteH264(rfbClientPtr client, int width, int height) {
    assert(width == client->screen->width && height == client->screen->height);
    if (window.tagged) {
        uint8_t prefix[16];
        uint32_t us;
        assert(tv115Prefix(&window, client->updateBuf, client->ublen, tv115Now(), prefix, &us));
        assert(us > 0 && prefix[3] == 2 && prefix[7] == (uint8_t)window.active.id);
        assert(prefix[15] == (window.sourceTagged ? '1' : '2'));
        assert((tv121Read32(prefix+12) == TV121_PUSH_TAG) == window.pushing);
    }
    frames++;
    client->ublen = 0;
    return 1;
}

static void request(rfbClientPtr client, int width, int height) {
    sraRegionPtr region = sraRgnCreateRect(0, 0, width, height);
    sraRgnOr(client->requestedRegion, region);
    sraRgnDestroy(region);
}

static void readBytes(int fd, void *buffer, size_t size) {
    assert(recv(fd, buffer, size, MSG_WAITALL) == (ssize_t)size);
}

static void input(rfbClientPtr client, int fd, const uint8_t *data, size_t length) {
    assert(write(fd, data, length) == (ssize_t)length);
    rfbProcessClientMessage(client);
    assert(client->sock != RFB_INVALID_SOCKET);
}

static void pipeline(rfbClientPtr c, int fd) {
    const uint8_t offer[] = {2,0,0,2, 0,0,0,50, 0xd4,0x56,0x57,0x32};
    const uint8_t old[] = {2,0,0,1, 0,0,0,50};
    const uint8_t next[] = {3,1,0,0,0,0,0,48,0,80};
    c->state = RFB_NORMAL;
    const uint8_t offerSource[] = {2,0,0,3, 0,0,0,50, 0xd4,0x56,0x57,0x32, 0xd4,0x53,0x52,0x31};
    const uint8_t mark[] = {214,'S','1',1,0,0,0,1}, end[] = {214,'S','1',0,0,0,0,1};
    input(c,fd,offerSource,sizeof(offerSource));
    assert(window.offered && window.sourceOffered);
    c->enableCursorShapeUpdates = TRUE;
    input(c,fd,next,sizeof(next));
    rfbMarkRectAsModified(c->screen,0,0,48,80);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion) && window.sourceTagged);
    input(c,fd,next,sizeof(next));
    input(c,fd,next,sizeof(next));
    assert(window.count==2);
    input(c,fd,mark,sizeof(mark));
    assert(marker==3 && window.count==2);
    input(c,fd,end,sizeof(end));
    assert(marker==2 && window.count==2);
    input(c,fd,mark,sizeof(mark));
    input(c,fd,old,sizeof(old));
    assert(marker==0 && !window.sourceOffered && window.count==0);
    sraRgnMakeEmpty(c->requestedRegion);
    const uint32_t previous = window.incoming.id;
    puts("TVSR1 PASS: negotiated labels, no input or request consumed, legacy opt-out");
    input(c, fd, offer, sizeof(offer));
    assert(c->preferredEncoding == 50 && window.offered);
    c->enableCursorShapeUpdates = TRUE;
    input(c, fd, next, sizeof(next));
    input(c, fd, next, sizeof(next));
    assert(window.count == 2);
    rfbMarkRectAsModified(c->screen, 0, 0, 48, 80);
    assert(rfbSendFramebufferUpdate(c, c->modifiedRegion));
    assert(window.active.id == previous + 1 && window.carried && !sraRgnEmpty(c->requestedRegion));
    assert(sraRgnEmpty(c->modifiedRegion));
    // A second request on a static screen is not permission to duplicate the image.
    const int before = frames;
    assert(rfbSendFramebufferUpdate(c, c->modifiedRegion) && frames == before);
    assert(window.count == 1);
    rfbMarkRectAsModified(c->screen, 4, 5, 8, 9);
    assert(rfbSendFramebufferUpdate(c, c->modifiedRegion));
    assert(window.active.id == previous + 2 && !window.carried && sraRgnEmpty(c->requestedRegion));
    assert(frames == before + 1);
    // A second viewer removes permission to carry another request.
    input(c, fd, next, sizeof(next));
    input(c, fd, next, sizeof(next));
    canPipeline = false;
    rfbMarkRectAsModified(c->screen, 1, 2, 5, 6);
    assert(rfbSendFramebufferUpdate(c, c->modifiedRegion));
    assert(!window.tagged && !window.count && sraRgnEmpty(c->requestedRegion));
    canPipeline = true;
    input(c, fd, next, sizeof(next));
    input(c, fd, next, sizeof(next));
    input(c, fd, old, sizeof(old));
    assert(!window.offered && !window.count && c->preferredEncoding == 50);
    c->enableCursorShapeUpdates = TRUE;
    rfbMarkRectAsModified(c->screen, 1, 2, 5, 6);
    assert(rfbSendFramebufferUpdate(c, c->modifiedRegion));
    assert(!window.tagged && sraRgnEmpty(c->requestedRegion));
    input(c, fd, offer, sizeof(offer));
    input(c, fd, next, sizeof(next));
    input(c, fd, next, sizeof(next));
    assert(window.count == 2);
    puts("TVW2 socket pair PASS: offer, two full requests, idle, viewer change, opt-out");
}

static void testSubscription(rfbClientPtr c, int fd, char *landscape) {
    const uint8_t offer[] = {2,0,0,5, 0,0,0,50, 0xd4,0x56,0x57,0x32,
        0xd4,0x53,0x52,0x31, 0xd4,0x50,0x53,0x31, 0xff,0xff,0xff,0x21};
    const uint8_t first[] = {3,0,0,0,0,0,0,48,0,80};
    const uint8_t rotated[] = {3,0,0,0,0,0,0,80,0,48};
    uint8_t ack[] = {215,'P','1',0,0,0,0,1,0,1,2,3};
    input(c,fd,offer,sizeof(offer));
    assert(window.push.offered && c->useNewFBSize && !c->useExtDesktopSize);
    c->enableCursorShapeUpdates = TRUE;
    input(c,fd,first,sizeof(first));
    const int before = frames;
    for (unsigned i = 0; i < 3; ++i) {
        rfbMarkRectAsModified(c->screen,0,0,48,80);
        assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
        assert(window.pushing && window.depth == i + 1);
        assert(!!sraRgnEmpty(c->requestedRegion) == (i == 2));
    }
    assert(frames == before + 3);
    // A delayed return path alone can grant one extra send, and only
    // after the stack has drained. Model time without sleeping.
    tick+=120000000;
    assert(!tv122Wake(c,&window,tick,100));
    assert(sraRgnEmpty(c->requestedRegion));
    assert(tv122Wake(c,&window,tick,0));
    assert(!tv122Wake(c,&window,tick,0));
    rfbMarkRectAsModified(c->screen,0,0,48,80);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(window.pushing && window.depth == 4 && sraRgnEmpty(c->requestedRegion));
    assert(!tv122Wake(c,&window,tick+100000000,0));
    ack[3] = 1; // request a key frame while still at the old limit
    input(c,fd,ack,sizeof(ack));
    input(c,fd,ack,sizeof(ack));
    assert(acknowledgments==1 && sraRgnEmpty(c->requestedRegion));
    ack[3]=0;
    ack[7]=2;
    input(c,fd,ack,sizeof(ack));
    input(c,fd,ack,sizeof(ack));
    assert(acknowledgments == 2 && !sraRgnEmpty(c->requestedRegion));
    assert(refreshes == 1 && !sraRgnEmpty(c->modifiedRegion));
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion) && frames == before + 5);
    rfbNewFramebuffer(c->screen,landscape,80,48,8,3,4);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    uint8_t size[16];
    readBytes(fd,size,sizeof(size));
    assert(tv121Read32(size+12) == (uint32_t)rfbEncodingNewFBSize);
    ack[7] = 3;
    input(c,fd,ack,sizeof(ack));
    assert(!window.push.running && sraRgnEmpty(c->requestedRegion) && refreshes == 1);
    input(c,fd,rotated,sizeof(rotated));
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(window.pushing && window.active.id == 6 && window.depth == 1);
    canPipeline = false;
    rfbMarkRectAsModified(c->screen,0,0,80,48);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(!window.push.running && !window.tagged && sraRgnEmpty(c->requestedRegion));
    // New subscription. Three outstanding frames, followed by a slow
    // receiver ACK while the request region is closed. No timer or sleep.
    canPipeline = true;
    input(c,fd,offer,sizeof(offer));
    c->enableCursorShapeUpdates = TRUE;
    input(c,fd,rotated,sizeof(rotated));
    for (unsigned i=0; i<3; ++i) {
        rfbMarkRectAsModified(c->screen,0,0,80,48);
        assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
        assert(window.pushing && window.pendingLimit == 3 && window.depth==i+1);
    }
    assert(sraRgnEmpty(c->requestedRegion));
    uint32_t seq = window.push.last-2;
    tv115BE32(ack+4,seq);
    tv115BE32(ack+8,262495);
    tick += 327520000;
    input(c,fd,ack,sizeof(ack));
    input(c,fd,ack,sizeof(ack));
    assert(window.push.pending==2 && window.push.blocked && sraRgnEmpty(c->requestedRegion));
    assert(window.push.delivery.queued.seq==seq && !window.push.resumedNs);
    tv115BE32(ack+4,seq+1);
    tv115BE32(ack+8,4391);
    tick += 20000000;
    input(c,fd,ack,sizeof(ack));
    assert(!sraRgnEmpty(c->requestedRegion) && window.push.pending==1);
    const uint64_t resumed = tick;
    rfbMarkRectAsModified(c->screen,0,0,80,48);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(window.pushing && window.pendingLimit==2 && window.depth==2);
    assert(window.signal.seq==seq && window.signal.holdUs==262495);
    assert(window.resumedNs==resumed && sraRgnEmpty(c->requestedRegion));
    tv115BE32(ack+4,seq+2);
    input(c,fd,ack,sizeof(ack));
    rfbMarkRectAsModified(c->screen,0,0,80,48);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(window.pendingLimit==2 && !window.signal.sampleNs && sraRgnEmpty(c->requestedRegion));
    tick += 600000000;
    tv115BE32(ack+4,seq+3);
    input(c,fd,ack,sizeof(ack));
    rfbMarkRectAsModified(c->screen,0,0,80,48);
    assert(rfbSendFramebufferUpdate(c,c->modifiedRegion));
    assert(window.pendingLimit==3 && !sraRgnEmpty(c->requestedRegion));
    adaptive = false;
    tick += 500000000;
    tv115BE32(ack+4,seq+4);
    tv115BE32(ack+8,262495);
    input(c,fd,ack,sizeof(ack));
    assert(!window.push.delivery.pressureNs && !window.push.delivery.queued.sampleNs);
    adaptive = true;
    puts("TVP1 delivery PASS: pressure, duplicate, single signal, expiry, opt-out");
    puts("TVP1 RFB PASS: 3+1 cap, drained TCP, duplicate ACK, deferred refresh, resize, old ACK, multi-viewer");
}

static void testLANOffer(rfbScreenInfoPtr screen) {
    const uint8_t offer[] = {2,0,0,1, 0xd4,0x4c,0x4e,0x31};
    const uint8_t mixed[] = {2,0,0,2, 0xd4,0x4c,0x4e,0x31, 0,0,0,0};
    char protocol[sz_rfbProtocolVersionMsg];
    for (int scenario = 0; scenario <= 5; ++scenario) {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        rfbClientPtr cl = rfbNewClient(screen, pair[0]);
        assert(cl);
        readBytes(pair[1], protocol, sizeof(protocol));
        cl->state = RFB_NORMAL;
        screen->authPasswdData = scenario ? (void *)screen : NULL;
        if (scenario == 1) cl->reverseConnection = TRUE;
        if (scenario == 2) cl->preferredEncoding = 50;
        if (scenario == 3) cl->readyForSetColourMapEntries = TRUE;
        if (scenario == 4) input(cl, pair[1], mixed, sizeof(mixed));
        else {
            assert(write(pair[1], offer, sizeof(offer)) == (ssize_t)sizeof(offer));
            rfbProcessClientMessage(cl);
        }
        if (scenario < 5) {
            assert(!lanStarts && cl->sock != RFB_INVALID_SOCKET);
            rfbCloseClient(cl);
        } else {
            assert(lanStarts == 1 && cl->sock == RFB_INVALID_SOCKET);
            char c;
            assert(read(pair[1], &c, 1) == 0);
        }
        rfbClientConnectionGone(cl);
        close(pair[1]);
        screen->authPasswdData = NULL;
    }
}

int main(void) {
    char portrait[48 * 80 * 4] = {0}, landscape[80 * 48 * 4] = {0};
    int sockets[2];
    int argumentCount = 0;
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    struct timeval timeout = {.tv_sec = 2};
    assert(setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    rfbScreenInfoPtr screen = rfbGetScreen(&argumentCount, NULL, 48, 80, 8, 3, 4);
    assert(screen);
    screen->frameBuffer = portrait;
    testLANOffer(screen);
    rfbClientPtr client = rfbNewClient(screen, sockets[0]);
    assert(client);
    assert(tv136LockSolo && tv136UnlockSolo);
    assert(tv136LockSolo(client));
    tv136UnlockSolo();
    assert(tv136LockSolo(client));
    tv136UnlockSolo();
    char protocol[sz_rfbProtocolVersionMsg];
    readBytes(sockets[1], protocol, sizeof(protocol));
    testMulti();
    client->state=RFB_NORMAL;
    TVMTFrame multi={.width=48,.height=80,.mask=5,.y={0,0,70}};
    uint8_t packet[TVMTSize];
    tvmtPack(&multi,packet);
    client->viewOnly=TRUE;
    input(client,sockets[1],packet,sizeof(packet));
    assert(!touchPackets);
    client->viewOnly=FALSE;
    input(client,sockets[1],packet,sizeof(packet));
    assert(touchPackets==1 && body140==2);
    const uint8_t idleOffer[]={2,0,0,5,0,0,0,50,0xd4,0x56,0x57,0x32,
        0xd4,0x53,0x52,0x31,0xd4,0x50,0x53,0x31,0xd4,0x49,0x44,0x31};
    input(client,sockets[1],idleOffer,sizeof(idleOffer));
    assert(offered140 && window.push.offered);
    const uint8_t oldOffer[]={2,0,0,4,0,0,0,50,0xd4,0x56,0x57,0x32,
        0xd4,0x53,0x52,0x31,0xd4,0x50,0x53,0x31};
    input(client,sockets[1],oldOffer,sizeof(oldOffer));
    assert(!offered140 && window.push.offered);
    puts("PASS TVI1 offered only by new client, TVP1 preserved");
    pipeline(client, sockets[1]);
    frames = resets = 0;
    client->preferredEncoding = 50;
    client->useNewFBSize = TRUE;
    client->useExtDesktopSize = TRUE;
    client->enableCursorShapeUpdates = TRUE;

    request(client, 48, 80);
    rfbNewFramebuffer(screen, landscape, 80, 48, 8, 3, 4);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(resets == 1 && frames == 0 && sraRgnEmpty(client->requestedRegion));
    assert(!window.tagged && !window.count);
    char resize[sz_rfbFramebufferUpdateMsg + sz_rfbFramebufferUpdateRectHeader +
        sz_rfbExtDesktopSizeMsg + sz_rfbExtDesktopScreen];
    readBytes(sockets[1], resize, sizeof(resize));

    /* A stale request that arrives after the notification can only affect one update. */
    request(client, 48, 48);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(resets == 2 && frames == 0 && client->preferredEncoding == 50);
    char raw[sz_rfbFramebufferUpdateMsg + sz_rfbFramebufferUpdateRectHeader + 48 * 48 * 4];
    readBytes(sockets[1], raw, sizeof(raw));
    uint32_t encoding;
    memcpy(&encoding, raw + sz_rfbFramebufferUpdateMsg + 8, sizeof(encoding));
    assert(ntohl(encoding) == rfbEncodingRaw);

    request(client, 80, 48);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(resets == 2 && frames == 1 && client->preferredEncoding == 50);

    request(client, 80, 48);
    rfbNewFramebuffer(screen, portrait, 48, 80, 8, 3, 4);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(resets == 3 && sraRgnEmpty(client->requestedRegion));
    readBytes(sockets[1], resize, sizeof(resize));
    request(client, 48, 80);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(frames == 2 && client->preferredEncoding == 50);

    testSubscription(client,sockets[1],landscape);
    rfbCloseClient(client);
    rfbScreenCleanup(screen);
    close(sockets[1]);
    return 0;
}
