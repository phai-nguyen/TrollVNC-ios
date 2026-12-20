// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

// TVMT1 snapshots use framebuffer coordinates and stable slots through lift.
enum { TVMTCount=5, TVMTSize=8+TVMTCount*4 };
typedef struct {
    uint16_t width, height;
    uint8_t mask;
    bool cancel;
    uint16_t x[TVMTCount], y[TVMTCount];
} TVMTFrame;
typedef enum { TVMTNone, TVMTBegin, TVMTStill, TVMTMove, TVMTEnd, TVMTCancel } TVMTPhase;

static inline bool tvmtSupports(const char *name) {
    const char suffix[]=" [TVMT1] [TVA2]";
    size_t n=name?strlen(name):0, k=sizeof(suffix)-1;
    return n>=k && !memcmp(name+n-k,suffix,k);
}
static inline void tvmtPut(uint8_t *p,uint16_t x) { p[0]=(uint8_t)(x>>8); p[1]=(uint8_t)x; }
static inline uint16_t tvmtGet(const uint8_t *p) { return (uint16_t)((p[0]<<8)|p[1]); }
static inline void tvmtPack(const TVMTFrame *f,uint8_t *p) {
    p[0]=216; p[1]='M'; p[2]='1'; p[3]=f->cancel?0x80:f->mask;
    tvmtPut(p+4,f->width); tvmtPut(p+6,f->height);
    for (int i=0;i<TVMTCount;i++) {
        tvmtPut(p+8+i*4,f->x[i]); tvmtPut(p+10+i*4,f->y[i]);
    }
}
static inline bool tvmtRead(const uint8_t *p,TVMTFrame *f) {
    if (p[0]!=216 || p[1]!='M' || p[2]!='1' || (p[3]>31 && p[3]!=0x80)) return false;
    f->width=tvmtGet(p+4); f->height=tvmtGet(p+6);
    f->cancel=p[3]==0x80; f->mask=p[3]&31;
    if (!f->width || !f->height) return false;
    for (int i=0;i<TVMTCount;i++) {
        f->x[i]=tvmtGet(p+8+i*4); f->y[i]=tvmtGet(p+10+i*4);
        if (f->x[i]>=f->width || f->y[i]>=f->height) return false;
    }
    return true;
}
static inline TVMTPhase tvmtPhase(const TVMTFrame *old,const TVMTFrame *next,int i) {
    unsigned bit=1u<<i;
    if (!(old->mask&bit)) return (next->mask&bit)?TVMTBegin:TVMTNone;
    if (next->cancel) return TVMTCancel;
    if (!(next->mask&bit)) return TVMTEnd;
    return old->x[i]==next->x[i] && old->y[i]==next->y[i]?TVMTStill:TVMTMove;
}
