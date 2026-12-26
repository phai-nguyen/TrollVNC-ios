// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV135Probe.h"
#include "../src/TV114Publish.h"
#include <cassert>
#include <cstdio>
#include <thread>
using namespace tv135;
int main() {
    Shadow s;
    auto probe=[&](uint64_t unlock, bool valid=true){
        s.observe(100*ms,114*ms,117*ms,125*ms,unlock,350000,valid);
    };
    probe(117650000); // Exactly 18 ms with an assumed 350 us dispatch.
    probe(118650000);
    probe(119650000);
    probe(119650001);
    probe(125000000); // Dispatch too late.
    probe(116999999); probe(125000001);
    probe(118000000,false);
    s.observe(105,104,106,107,106,0,true);
    s.observe(100,105,103,107,104,0,true);
    s.observe(100,103,104,102,101,0,true);
    assert(s.replaced==11 && s.inside==5 && s.invalid==4);
    assert(s.le18==1 && s.le19==2 && s.le20==3);
    Shadow edge;
    edge.observe(1,2,3,UINT64_MAX,UINT64_MAX-1,100,true);
    assert(edge.inside==1 && !edge.le20);
    Batch b;
    Span v{7,ms,400000,15000000,350000,1,true};
    for(unsigned i=1;i<=120;++i) {
        v.start=20*i*ms;
        assert(b.add(v,7,v.start+(i==1?tickNs:tickNs+1))==(i==120));
    }
    assert(b.drains==120 && b.over==119 && b.held==120*tickNs+119);
    assert(b.submit==48000000 && b.maximum==tickNs+1);
    assert(!b.add(v,8,v.start+1) && !b.count);
    assert(!b.add(v,7,v.start-1) && !b.count);
    assert(!b.add(v,7,v.start+1) && b.count==1);
    v.start+=5000*ms;
    assert(!b.add(v,7,v.start+1) && b.count==1);
    v.valid=false;
    assert(!b.add(v,7,v.start+1) && !b.count);
    Release rel;
    TV114Publish pub;
    TV129Wake wake;
    std::thread writer([&](){ for (unsigned i=1;i<=100000;i++) rel.note(i); });
    uint64_t before=0;
    for(unsigned i=1;i<=100000;i++) {
        pub.offer(5);wake.request();
        const auto t=rel.last.load(std::memory_order_relaxed);
        assert(t>=before);before=t;
        s.observe(1,2,3,100000,t,0,true);
        assert(pub.valid(5) && !pub.valid(6) && wake.take());
        wake.arrived();assert(pub.invalidate());
    }
    writer.join();
    rel.note(100);
    assert(rel.last.load()==100000);
    puts("PASS: age cutoffs, rotation/epoch, time order, restart, 60 Hz boundary, 100000 independent reads");
}
