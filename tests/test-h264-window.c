// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV115Window.h"
#include <assert.h>
#include <stdio.h>

static void testPush(void) {
    TV121Push p = {0};
    uint64_t ns;
    assert(!tv121Reserve(&p,true,true,10));
    p.offered = true;
    assert(!tv121Reserve(&p,true,false,11));
    assert(!tv121Reserve(&p,false,true,12));
    p.last = UINT32_MAX - 1;
    for (unsigned i = 0; i < 3; ++i)
        assert(tv121Reserve(&p,true,i == 0,20 + i));
    assert(p.pending == 3 && p.last == 1);
    for (unsigned i = 0; i < 20000; ++i) {
        assert(!tv121Reserve(&p,true,false,i + 23));
        assert(!tv121Release(&p,p.last,i + 23,&ns));
        assert(p.pending == 3);
    }
    assert(tv121Release(&p,UINT32_MAX,50000,&ns) && ns == 49980);
    assert(p.resumedNs == 50000 && !tv121Release(&p,UINT32_MAX,50001,&ns));
    assert(tv121Release(&p,0,50002,&ns) && tv121Release(&p,1,50003,&ns));
    assert(!p.pending && p.running && tv121Reserve(&p,true,false,50004));
    tv121Stop(&p);
    assert(!tv121Release(&p,2,50005,&ns) && !p.running);
    assert(tv121Reserve(&p,true,true,50006) && p.last == 3);
    assert(!tv121Release(&p,2,50007,&ns));
    assert(!tv121Reserve(&p,false,false,50008) && !p.running);
    puts("TVP1 PASS: cap, 20000 blocked offers, ACK order, wrap, reset, opt-out");
}

static void testStall(void) {
    TV121Push p = {0};
    uint64_t age;
    p.offered = true;
    p.last = UINT32_MAX-2;
    for (unsigned i=0;i<3;++i) assert(tv121Reserve(&p,true,i==0,1+i*30000000ULL));
    assert(!tv122Grant(&p,80000001,0));
    assert(!tv122Grant(&p,90000001,1));
    assert(!tv122Grant(&p,90000001,-1));
    assert(!tv122Grant(&p,350000002,0));
    assert(tv122Grant(&p,90000001,0));
    assert(!tv122Grant(&p,90000001,0));
    TV121Push raced = p;
    assert(tv121Release(&raced,UINT32_MAX-1,90000002,&age) && !raced.extra);
    assert(tv121Reserve(&raced,true,false,90000003));
    assert(!tv121Reserve(&raced,true,false,90000004));
    assert(tv121Reserve(&p,true,false,90000002) && p.pending==4 && p.last==1);
    for (int i=0;i<20000;i++) {
        assert(!tv122Grant(&p,90000003+i,0));
        assert(!tv121Reserve(&p,true,false,90000003+i));
    }
    for (unsigned i=0;i<4;i++) {
        const uint32_t seq = (uint32_t)(UINT32_MAX-1+i);
        assert(tv121Release(&p,seq,200000000+i,&age));
        assert(!tv121Release(&p,seq,200000001+i,&age));
        assert(!tv122Grant(&p,210000000,0));
        assert(p.pending==3-i);
    }
    assert(!p.draining && p.resumedNs==200000001);
    for (int i=0;i<3;i++) assert(tv121Reserve(&p,true,false,280000000+i));
    assert(!tv122Grant(&p,400000000,0));
    assert(tv122Grant(&p,600000000,0));
    tv121Stop(&p);
    assert(!p.extra && !p.draining && !p.refreshDue && !tv122Grant(&p,700000000,0));
    assert(!tv121Reserve(&p,true,false,700000000));
    puts("TVP1 PASS: one extra, 20000 blocked, time and TCP guards, cooldown, racing ACK, wrap and reset");
}

static void testPacket(void) {
    const uint8_t prefix[16] = {0,0,0,2,0,0,0,36,0,0,0x40,0,0xd4,0x50,0x53,0x31};
    const uint8_t rect[12] = {0,0,0,0,8,160,4,218,0,0,0,50};
    const uint8_t sz[8] = {0,0,0,6,0,0,0,1};
    const uint8_t au[6] = {0,0,0,1,0x65,0x80};
    uint8_t packet[42] = {0}, old[42] = {0};
    uint32_t wire[2];
    memcpy(wire,sz,sizeof(wire));
    memcpy(old,prefix,16);
    memcpy(old+16,rect,12);
    memcpy(old+28,sz,8);
    memcpy(old+36,au,6);
    memcpy(packet+36,au,6);
    for (size_t i=0;i<36;i++)
        assert(!tv130Packet(packet,i,prefix,rect,12,wire));
    assert(!tv130Packet(packet,36,prefix,rect,13,wire));
    assert(!tv130Packet(packet,37,prefix,rect,12,wire));
    assert(!packet[3] && tv130Packet(packet,36,prefix,rect,12,wire));
    assert(!memcmp(packet,old,sizeof(old)));
    puts("PASS TVP1 in-place header identical to legacy wire bytes, body intact");
}

int main(void) {
    testPacket();
    testStall();
    testPush();
    TV115Window w;
    memset(&w, 0, sizeof(w));
    tv115Record(&w, true, true, true);
    assert(!tv115Take(&w, true) && !w.tagged);
    w.offered = true;
    w.incoming.id = 0x01020304;
    w.incoming.receivedNs = 100;
    tv115Record(&w, true, true, true);
    ++w.incoming.id;
    tv115Record(&w, true, true, false);
    assert(tv115Take(&w, true) && w.active.id == 0x01020304 && w.count == 1);
    const uint8_t original[] = {0,0,0,1};
    const uint8_t expected[] = {0,0,0,2,1,2,3,4,0,1,2,3,0xd4,0x56,0x57,0x32};
    uint8_t out[16];
    uint32_t us = 0;
    assert(tv115Prefix(&w, original, 4, 100 + 0x010203ULL * 1000, out, &us));
    assert(us == 0x010203 && !memcmp(out, expected, sizeof(out)) && original[3] == 1);
    assert(!tv115Prefix(&w, original, 3, 100, out, &us));
    assert(tv115Prefix(&w, original, 4, UINT64_MAX, out, &us) && us == UINT32_MAX);
    assert(!tv115Take(&w, true) && w.tagged && w.active.id == 0x01020305 && !w.count);
    assert(!tv115Take(&w, true) && !w.tagged);
    for (unsigned i = 0; i < 20000; ++i) {
        w.incoming.id = i;
        tv115Record(&w, true, true, i == 0);
        assert(w.count <= 2);
    }
    assert(tv115Take(&w, true) && w.active.id == 0);
    assert(!tv115Take(&w, true) && w.active.id == 19999);
    tv115Record(&w, true, true, true);
    tv115Record(&w, true, true, false);
    tv115Record(&w, true, false, false);
    assert(w.count == 1);
    tv115Record(&w, false, true, false);
    assert(w.count == 0);
    tv115Record(&w, true, true, false);
    assert(w.count == 0);
    tv115Record(&w, true, true, true);
    tv115Record(&w, true, true, false);
    assert(!tv115Take(&w, false) && !w.count && !w.tagged);
    puts("TVW2 queue, bounded burst, refresh, partial, fallback and prefix PASS");
    return 0;
}
