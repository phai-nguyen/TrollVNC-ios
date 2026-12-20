// SPDX-License-Identifier: GPL-2.0-or-later
#include "../src/TVMT1.h"
#include <assert.h>
static void testMulti(void) {
    TVMTFrame a = { .width=2208, .height=1242, .mask=3, .x={0,2207}, .y={1241,0} }, b;
    uint8_t buf[TVMTSize];
    tvmtPack(&a,buf);
    const uint8_t expected[TVMTSize]={216,'M','1',3,8,160,4,218,0,0,4,217,8,159,0,0};
    assert(!memcmp(expected,buf,sizeof(buf)));
    assert(tvmtRead(buf,&b) && b.mask==3 && b.x[1]==2207 && b.y[0]==1241);
    for (int i=0;i<32;i++) {
        a.mask=i;
        tvmtPack(&a,buf);
        assert(tvmtRead(buf,&b) && b.mask==i);
        for (int j=0;j<32;j++) {
            TVMTFrame prev=a; prev.mask=j;
            for(int k=0;k<5;k++) {
                int bit=1<<k;
                TVMTPhase p=tvmtPhase(&prev,&b,k);
                assert(p==((j&bit) ? ((i&bit)?TVMTStill:TVMTEnd) : ((i&bit)?TVMTBegin:TVMTNone)));
            }
        }
    }
    a.mask=3; b=a; b.mask=2; b.x[1]--;
    assert(tvmtPhase(&a,&b,0)==TVMTEnd && tvmtPhase(&a,&b,1)==TVMTMove);
    b.cancel=true; b.mask=0;
    assert(tvmtPhase(&a,&b,1)==TVMTCancel);
    tvmtPack(&b,buf);
    assert(tvmtRead(buf,&a) && a.cancel && !a.mask);
    buf[3]=129; assert(!tvmtRead(buf,&a));
    buf[3]=32; assert(!tvmtRead(buf,&a));
    buf[3]=1; buf[8]=255; assert(!tvmtRead(buf,&a));
    buf[8]=0; buf[4]=buf[5]=0; assert(!tvmtRead(buf,&a));
    buf[4]=8; buf[2]='2'; assert(!tvmtRead(buf,&a));
}
#ifndef TVMT_TEST_EMBEDDED
int main(void) { testMulti(); }
#endif
