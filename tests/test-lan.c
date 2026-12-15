// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "TVLAN.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static void testMeter(void) {
    TVLANMeter meter = {.previous = 1000};
    TVLANRate rate = {0};
    tvLANRecord(&meter, &rate, 1, 30000);
    assert(!meter.started && !rate.bytes);
    tvLANRecord(&meter, &rate, 2, 501000);
    assert(meter.started && !rate.bytes);
    for (unsigned i = 1; i <= 100; ++i)
        tvLANRecord(&meter, &rate, i+2, 501000 + 10000 * i);
    assert(rate.bytes == TVLANBlock * 100 && rate.elapsedUs == 1000000);
    assert(tvLANMbps(rate) > 26.214 && tvLANMbps(rate) < 26.215);
    assert(rate.maxGapUs == 10000 && rate.lowKbps == 26214 && rate.windows == 1);
    tvLANRecord(&meter, &rate, 103, 2701000);
    assert(rate.maxGapUs == 1200000 && rate.lowKbps == 0 && rate.windows == 2);
    tvLANRecord(&meter, &rate, 104, 4851000);
    assert(rate.windows == 4 && rate.maxGapUs == 2150000 && rate.lowKbps == 0);
    TVLANRate sample = {.elapsedUs = 11800000, .bytes = 326900000};
    assert(tvLANMbps(sample) > 221.6 && tvLANMbps(sample) < 221.7);
    assert(tvLANInterface("en0") && tvLANInterface("bridge100") && tvLANInterface("ap1"));
    assert(!tvLANInterface("pdp_ip0") && !tvLANInterface("utun0") && !tvLANInterface("lo0"));
    assert(tvLANSubnet(0xac140a01u, 0xac140a02u, 0xfffffff0u));
    assert(tvLANSubnet(0xc0a80102u, 0xc0a80103u, 0xffffff00u));
    assert(!tvLANSubnet(0xc0a80102u, 0xc0a80203u, 0xffffff00u));
    assert(!tvLANSubnet(0xc0a80102u, 0xc0a801ffu, 0xffffff00u));
    assert(!tvLANSubnet(0xc0a80102u, 0xc0a80102u, 0xffffff00u));
    assert(!tvLANSubnet(0x7f000001u, 0x7f000002u, 0xffffff00u));
}
static bool cancel(void *opaque) { (void)opaque; return true; }
static void testErrors(void) {
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    TVLANLink link = {.fd = pair[0], .cancelled = cancel};
    TVLANResult result;
    assert(!tvLANRun(&link, false, &result) && errno == ECANCELED);
    link.cancelled = NULL;
    char c;
    assert(!tvLANIO(&link, false, &c, 1));
    assert(errno == ETIMEDOUT);
    assert(write(pair[1], "OLD!", 4) == 4);
    assert(!tvLANRun(&link, false, &result) && !link.confirmed && errno == EPROTO);
    uint8_t offer[8];
    assert(read(pair[1], offer, sizeof(offer)) == 8 && offer[0] == 2 && offer[3] == 1);
    assert(recv(pair[1], &c, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN);
    uint8_t bad[4] = {0,0,0,2}, buffer[TVLANBlock+4];
    assert(write(pair[1], bad, sizeof(bad)) == 4);
    assert(!tvLANStream(&link, false, &result.down, buffer) && errno == EPROTO);
    close(pair[1]);
    assert(!tvLANIO(&link, false, &c, 1) && errno == ECONNRESET);
    close(pair[0]);
}

static TVLANResult serverResult;
static void *serve(void *opaque) {
    TVLANLink link = {.fd = *(int *)opaque, .deadline = tvLANNow() + TVLANIdleUs};
    assert(tvLANWord(&link, false, 0x02000001) && tvLANWord(&link, false, 0xd44c4e31));
    assert(tvLANRun(&link, true, &serverResult));
    return NULL;
}
static void testPair(void) {
    int pair[2], small = 4096;
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    for (unsigned i = 0; i < 2; ++i)
        assert(setsockopt(pair[i], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, serve, &pair[1]));
    TVLANLink link = {.fd = pair[0]};
    TVLANResult result;
    assert(tvLANRun(&link, false, &result));
    assert(!pthread_join(thread, NULL));
    assert(result.down.bytes && result.up.bytes && result.down.elapsedUs && result.up.elapsedUs);
    assert(memcmp(&serverResult, &result, sizeof(result)) == 0);
    close(pair[0]);
    close(pair[1]);
}
int main(void) {
    testMeter();
    testErrors();
    testPair();
    puts("PASS TVL1 timing, subnet, cancellation, timeout, legacy, bad sequence, EOF, fragmented duplex");
    return 0;
}
