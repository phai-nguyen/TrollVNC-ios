// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "TV128Wire.h"
#include <math.h>

// ReplayKit audio callbacks may end part way through a 20 ms packet.
typedef struct {
    int16_t pcm[TV128Frames];
    unsigned rate, used, phase, count;
    int64_t sum;
} TV128PCM;
static inline int32_t tv128Sample(const uint8_t *p, unsigned width, bool fp) {
    if (fp) {
        float f;
        memcpy(&f,p,4);
        if (!isfinite(f)) return 0;
        if (f>=1) return 32767;
        if (f<=-1) return -32768;
        return (int32_t)(f*32768);
    }
    if (width==2) {
        int16_t n;
        memcpy(&n,p,2);
        return n;
    }
    int32_t n;
    memcpy(&n,p,4);
    return n>>16;
}
static inline bool tv128Convert(TV128PCM *s,const void *plane0,const void *plane1,
        unsigned frames,unsigned rate,unsigned channels,unsigned width,bool fp,
        void (*sink)(void *,const int16_t *),void *ctx) {
    if (!s || !plane0 || !sink || rate<8000 || rate>192000 || !channels || channels>2 ||
        (width!=4 && (width!=2 || fp)) || (plane1 && channels!=2)) return false;
    if (s->rate!=rate) { memset(s,0,sizeof(*s)); s->rate=rate; }
    const uint8_t *left=(const uint8_t *)plane0;
    const uint8_t *right=(const uint8_t *)plane1;
    for (unsigned i=0;i<frames;i++) {
        int32_t n=tv128Sample(left,width,fp);
        left+=width;
        if (channels==2) {
            n=(n+tv128Sample(right?right:left,width,fp))/2;
            if (right) right+=width;
            else left+=width;
        }
        s->sum+=n;
        s->count++;
        s->phase+=TV128Rate;
        if (s->phase<rate) continue;
        int16_t out=(int16_t)(s->sum/s->count);
        s->sum=0;
        s->count=0;
        do {
            s->phase-=rate;
            s->pcm[s->used++]=out;
            if (s->used==TV128Frames) {
                s->used=0;
                sink(ctx,s->pcm);
            }
        } while (s->phase>=rate);
    }
    return true;
}
