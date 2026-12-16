// SPDX-License-Identifier: GPL-2.0-only
#include "../audio/TV128Wire.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    assert(!tv128Share(0,0) && !tv128Share(0,0.5f));
    assert(tv128Share(1,0) && !tv128Share(1,0.2f));
    assert(!tv128Share(2,0) && tv128Share(2,0.5f));
    assert(!tv128Share(3,0.5f) && !tv128Share(2,-1));
    uint8_t offer[TV128OfferSize]={0}, key[65]={4}, token[16]={9};
    tv128Offer(offer,54321,key,token);
    assert(tv128OfferPort(offer)==54321);
    offer[7]=3; assert(!tv128OfferPort(offer));
    tv128Offer(offer,80,key,token); assert(!tv128OfferPort(offer));
    int16_t samples[TV128Frames]={123,-456};
    uint8_t p[TV128PacketSize];
    TV128Sequence rx={0};
    tv128Pack(p,token,1,42,samples);
    assert(!tv128Read(p,sizeof(p)-1,token,&rx));
    token[0]++; assert(!tv128Read(p,sizeof(p),token,&rx)); token[0]--;
    assert(tv128Read(p,sizeof(p),token,&rx) && rx.last==42 && rx.mode==1);
    assert(!memcmp(p+TV128Header,samples,sizeof(samples)));
    assert(!tv128Read(p,sizeof(p),token,&rx));
    tv128Pack(p,token,2,41,samples); assert(!tv128Read(p,sizeof(p),token,&rx));
    tv128Pack(p,token,9,43,samples); assert(!tv128Read(p,sizeof(p),token,&rx));
    tv128Pack(p,token,2,45,samples); assert(tv128Read(p,sizeof(p),token,&rx));
    assert(rx.mode==2 && rx.missing==2);
    tv128Pack(p,token,0,46,NULL); assert(tv128Read(p,sizeof(p),token,&rx)&&!rx.mode);
    assert(!tv128Read(p,sizeof(p),token,&rx));
    assert(TV128PacketSize+100<1200);
    puts("PASS audio modes, volume, registration, stale sessions, loss, stop, replay, MTU");
}
