// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV139Study.h"
#include <cassert>
#include <thread>
#include <cstring>
#include <type_traits>
#include <cstdio>

int main() {
    static_assert(std::is_trivial<tv139::Inbox>::value, "calloc");
    TV139Contact c{};
    TVMTFrame f{}; f.width=2208; f.height=1242;
    TV139Motion ev{};
    f.mask=1;
    assert(!tv139Visit(&c,&f,false,10,true,&ev));
    assert(!tv139Visit(&c,&f,false,11,true,&ev));
    assert(tv139Visit(&c,&f,true,12,true,&ev));
    assert(ev.down==1 && ev.move==3 && ev.pressedAt==10 && ev.start==12);
    assert(!tv139Visit(&c,&f,true,13,true,&ev));
    f.mask=0; assert(!tv139Visit(&c,&f,false,14,true,&ev));
    tv139::History h;
    assert(!h.first(10,20)); h.changed(10); h.changed(13); h.changed(25);
    assert(h.first(12,25)==13 && h.first(13,25)==13 && h.first(14,20)==0);
    for(unsigned i=30;i<70;++i) h.changed(i);
    assert(!h.first(12,25) && h.first(41,44)==41);
    tv139::Mark m{ev,15,7,0};
    tv139::Burst b{};
    assert(!b.take(m,7,2208,1242,14) && !b.take(m,8,2208,1242,17));
    assert(!b.take(m,7,1242,2208,17));
    for(unsigned i=1;i<=8;++i){
        assert(b.take(m,7,2208,1242,14+i)==i);
        assert(!b.take(m,7,2208,1242,14+i));
    }
    assert(!b.take(m,7,2208,1242,25));
    m.event.move++;
    assert(!b.take(m,7,2208,1242,16+1500*tv139::ms));
    assert(b.take(m,7,2208,1242,16)==1);
    tv139::Inbox in{};
    std::atomic<bool> go{true};
    std::thread writer([&]{
        for (unsigned i=1;i<=50000;++i) {
            m.event.move=i; m.dispatched=2*i; m.epoch=3*i;
            in.put(m);
        }
        go=false;
    });
    do {
        tv139::Mark out{};
        if (in.peek(out)) assert(out.dispatched==2*out.event.move && out.epoch==3*out.event.move);
    } while(go);
    writer.join();
    tv139::Lines lines{};
    volatile unsigned size=700; char longer[701]; memset(longer,'a',size); longer[size]=0;
    assert(!lines.add("%s",longer) && !lines.used);
    for(unsigned i=0;i<11;++i) assert(lines.add("Mẫu %u",i)==bool(TV139_DEFER));
    assert(!lines.add("n=%u",11u));
    unsigned read=0;
    lines.drain([&](const char *line) {
        char tmp[32];snprintf(tmp,sizeof(tmp),"Mẫu %u",read++);
        assert(!strcmp(tmp,line));
    });
    assert(!lines.used && read==(TV139_DEFER?11u:0u));
    printf("PASS A11 V10.41 reporting=%d rotation expiry 8 samples + 50000 concurrent writes\n",TV139_DEFER);
}
