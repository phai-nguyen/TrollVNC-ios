// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

// TCP registration after VNC authentication. Only the public key and a
// session marker cross RFB. The fresh P-256 private key never leaves A14.
// UDP plaintext is encrypted by Security.framework before transmission.
enum { TV128Register = 216, TV128OfferSize = 88, TV128Rate = 24000,
       TV128Frames = 480, TV128Header = 29, TV128PacketSize = TV128Header + 2*TV128Frames };
static inline bool tv128Share(unsigned mode, float volume) {
    return (mode == 1 && volume == 0) || (mode == 2 && volume > 0 && volume <= 1);
}
static inline void tv128Offer(uint8_t *p, uint16_t port, const uint8_t *pub, const uint8_t *token) {
    p[0]=TV128Register; memcpy(p+1,"TVA1",4);
    p[5]=(uint8_t)(port>>8); p[6]=(uint8_t)port;
    memcpy(p+7,pub,65); memcpy(p+72,token,16);
}
static inline uint16_t tv128OfferPort(const uint8_t *p) {
    if (p[0]!=TV128Register || memcmp(p+1,"TVA1",4) || p[5]<4 || p[7]!=4) return 0;
    return (uint16_t)(p[5]*256+p[6]);
}
static inline void tv128Pack(uint8_t *p, const uint8_t *token, unsigned mode, uint64_t seq, const int16_t *pcm) {
    memcpy(p,"TVA1",4); memcpy(p+4,token,16); p[20]=(uint8_t)mode;
    for (int i=0;i<8;i++) p[21+i]=(uint8_t)(seq>>(56-i*8));
    if (pcm) memcpy(p+TV128Header,pcm,TV128Frames*2);
    else memset(p+TV128Header,0,TV128Frames*2);
}
typedef struct { uint64_t last, missing; unsigned mode; } TV128Sequence;
static inline bool tv128Read(const uint8_t *p, size_t n, const uint8_t *token, TV128Sequence *s) {
    if (n!=TV128PacketSize || memcmp(p,"TVA1",4) || memcmp(p+4,token,16) || p[20]>2) return false;
    uint64_t seq=0;
    for (int i=0;i<8;i++) seq=seq*256+p[21+i];
    if (seq<=s->last) return false;
    // A new broadcast starts at a new uptime-based sequence.
    if (s->last && seq-s->last<=10000) s->missing+=seq-s->last-1;
    s->last=seq; s->mode=p[20];
    return true;
}
