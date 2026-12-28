// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV137Trace.h"
#include <cassert>
#include <cstring>
#include <type_traits>
int main() {
    using namespace tv137;
    static_assert(std::is_trivial<Batch>::value && std::is_trivial<Row>::value);
    assert(us(33333999)==33333 && us(UINT64_MAX)==UINT32_MAX);
    assert(flags(true,false,true,true,33000000,false,false,33000001,18000000)==269);
    assert(flags(true,false,false,false,0,false,false,0,18000001)==513);
    assert(flags(false,false,false,false,0,false,false,0,19000000)==0);
    Batch b{};
    unsigned count=0;
    auto emit=[&](unsigned n,const char *s) {
        assert(n && std::strlen(s)<sizeof(b.bytes));
        count+=n;
        printf("V10.41 RFB50 client=abc phase=timing137 n=%u us=%s\n",n,s);
    };
    for (unsigned i=1;i<=240;i++) {
        const unsigned f=flags(i%3==0,true,false,false,33000000ULL+i%2,true,true,
                               i==6 ? 34000000 : 16000000,i%6==0 ? 18999000 : 16000000) | (i%12==0 ? (unsigned)earlySwap : 0u);
        Row r={i+1u+(i>=100),{i*2u,i/3u,i/20u},i,f,15000,(i%6==0 ? 3999u : 1000u),(i%6==0 ? 19020u : 16500u),
               33000,16000,500,15400,90,300,(i==6 ? 34000u : 16000u)};
        b.append(r,16666000,emit);
    }
    b.flush(emit); b.flush(emit);
    assert(count==240);
    puts("V10.41 RFB50 client=abc phase=handoff136 enabled=1 limitMs=19 movedTotal=80 writtenTotal=80 maxAgeMs=18.999 olderTotal=0 samplesTotal=240 capWireP95Ms=34 over33Total=120 earlyMode=1 earlyMoved=20 earlyWritten=20 final=1");
    count=0;
    auto extremes=[&](unsigned n,const char *s) {count+=n;assert(std::strlen(s)<768);};
    for(unsigned i=0;i<1000;i++) {
        Row r;
        std::memset(&r,255,sizeof r);
        r.frame=i+1;
        b.append(r,UINT64_MAX,extremes);
    }
    b.flush(extremes);
    assert(count==1000);
}
