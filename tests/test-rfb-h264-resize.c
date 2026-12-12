// SPDX-License-Identifier: GPL-2.0-only
#include <arpa/inet.h>
#include <assert.h>
#include <rfb/rfb.h>
#include <rfb/rfbregion.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int resets, frames;

void tv111SetH264Selected(rfbClientPtr client, rfbBool selected) {
    (void)client;
    (void)selected;
}

int tv111H264Defer(rfbClientPtr client) {
    (void)client;
    return -1;
}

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
    rfbClientPtr client = rfbNewClient(screen, sockets[0]);
    assert(client);
    char protocol[sz_rfbProtocolVersionMsg];
    readBytes(sockets[1], protocol, sizeof(protocol));
    client->preferredEncoding = 50;
    client->useNewFBSize = TRUE;
    client->useExtDesktopSize = TRUE;
    client->enableCursorShapeUpdates = TRUE;

    request(client, 48, 80);
    rfbNewFramebuffer(screen, landscape, 80, 48, 8, 3, 4);
    assert(rfbSendFramebufferUpdate(client, client->modifiedRegion));
    assert(resets == 1 && frames == 0 && sraRgnEmpty(client->requestedRegion));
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

    rfbCloseClient(client);
    rfbScreenCleanup(screen);
    close(sockets[1]);
    return 0;
}
