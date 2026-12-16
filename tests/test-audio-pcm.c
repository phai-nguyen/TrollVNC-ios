// SPDX-License-Identifier: GPL-2.0-only
#include "../audio/TV128PCM.h"
#include <assert.h>
#include <stdio.h>
static unsigned packets;
static int16_t target;
static void consume(void *context, const int16_t *p) {
    (void)context;
    for(int i=0;i<TV128Frames;i++) assert(p[i]==target);
    packets++;
}
int main(void) {
    TV128PCM s={0};
    int16_t pcm[2048];
    for(int i=0;i<1024;i++){pcm[i*2]=2000;pcm[i*2+1]=-1000;}
    target=500;
    for(int i=0;i<50;i++) assert(tv128Convert(&s,pcm,NULL,960,48000,2,2,false,consume,NULL));
    assert(packets==50);
    s=(TV128PCM){0}; packets=0;
    float left[882]={0},right[882]={0};
    for(int i=0;i<882;i++) left[i]=0.5f;
    target=8192;
    for(int i=0;i<50;i++) assert(tv128Convert(&s,left,right,882,44100,2,4,true,consume,NULL));
    assert(packets==50);
    assert(!tv128Convert(&s,NULL,NULL,400,44100,2,2,false,consume,NULL));
    assert(!tv128Convert(&s,pcm,NULL,400,0,1,2,false,consume,NULL));
    assert(!tv128Convert(&s,pcm,NULL,400,48000,3,2,false,consume,NULL));
    assert(!tv128Convert(&s,pcm,NULL,400,48000,1,3,false,consume,NULL));
    puts("PASS PCM conversion, mono mix, 44.1/48 kHz timing, float planar, invalid layout");
}
