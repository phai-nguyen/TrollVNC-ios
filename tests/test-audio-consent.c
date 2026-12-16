// SPDX-License-Identifier: GPL-2.0-only
#include "../audio/TV128Consent.h"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
int main(void) {
    TV128Consent c={0};
    assert(tv128LocalTap(0,1000) && !tv128LocalTap(900,1000) && tv128LocalTap(1000,2100000));
    assert(!tv128Authorized(&c,1000));
    tv128Select(&c,2,1000);
    assert(tv128Authorized(&c,1000000));
    assert(!tv128Authorized(&c,61001000) && !c.mode);
    tv128Select(&c,1,70000000);
    assert(tv128Live(&c,71000000));
    assert(tv128Live(&c,71500000));
    assert(!tv128Live(&c,75000000) && !c.mode);
    tv128Select(&c,2,76000000);
    assert(tv128Live(&c,77000000));
    tv128Select(&c,0,77010000);
    assert(!tv128Live(&c,77100000));
    int pair[2];
    assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    assert(!fcntl(pair[0],F_SETFL,O_NONBLOCK));
    assert(tv128Blocking(pair[0]) && !(fcntl(pair[0],F_GETFL,0)&O_NONBLOCK));
    assert(!tv128Blocking(-1));
    close(pair[0]); close(pair[1]);
    puts("PASS pending consent timeout, stale heartbeat, stop, blocking control socket");
}
