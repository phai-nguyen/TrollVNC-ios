// SPDX-License-Identifier: GPL-2.0-only
#ifndef TV103_FINISH_H
#define TV103_FINISH_H
#include "TV102SampleRFB.h"
// Fixed-fixture profile only. Do not use these expected counters/digest for live.
static inline void tv103End(uint8_t message[65],int request){
    static const uint8_t sha[32]={0x75,0x2a,0x01,0xb2,0xc9,0xae,0x0f,0x25,0x2c,0x0b,0x33,0x06,0x93,0xbc,0xb7,0xde,0xeb,0x1b,0x33,0x51,0x7c,0xe8,0x8a,0x16,0x86,0x20,0x5d,0x3d,0x7c,0x20,0x62,0x33};
    memset(message,0,65);message[0]=248;message[4]=request?128:0;message[7]=1;message[8]=56;
    memcpy(message+9,"TV13",4);message[13]=1;message[14]=1;
    // Sequence starts at one; 120 frames; 65370 Annex B bytes (0xff5a).
    message[20]=120;message[24]=120;message[31]=0xff;message[32]=0x5a;
    memcpy(message+33,sha,32);
}
static inline int tv103FinishServer(TV102Socket s,int64_t deadline){
    uint8_t request[65],reply[65],expected[65];tv103End(request,1);tv103End(expected,0);
    return tv102Write(s,request,sizeof(request),deadline)&&tv102Read(s,reply,sizeof(reply),deadline)&&!memcmp(reply,expected,65);
}
static inline int tv103FinishClient(TV102Socket s,int64_t deadline){
    uint8_t request[65],expected[65],reply[65];tv103End(expected,1);tv103End(reply,0);
    return tv102Read(s,request,sizeof(request),deadline)&&!memcmp(request,expected,65)&&tv102Write(s,reply,sizeof(reply),deadline);
}
#endif
