// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV121Push.h"
#include "../src/TV117Rate.h"
#include <cassert>
#include <cstdio>

static constexpr uint64_t ms = 1000000ULL;

static void testSamples() {
    // Selected paired ACKs. Times relative to the first event + 1s.
    // Not a simulation of changed traffic after adjusting the bitrate.
    struct Sample { uint32_t seq, timeMs, elapsedUs, holdUs; bool trigger; };
    const Sample samples[] = {
        {758,1000,327520,262495,true}, {812,3759,394020,315214,true},
        {824,4889,344010,159250,true}, {826,5015,392510,191337,false},
        {829,5728,712070,467342,false}, {830,5851,753790,195386,false},
        {831,5851,735760,4391,false}, {832,5981,252760,93142,false},
        {833,6006,154210,53887,true}, {1781,28297,313400,234100,true}
    };
    TV126Delivery d{};
    for (auto x : samples) {
        uint64_t now = x.timeMs * ms;
        tv126Observe(&d, true, x.seq, now, x.elapsedUs * 1000ULL, x.holdUs, false);
        const auto signal = tv126Take(&d, now);
        assert(!!signal.sampleNs == x.trigger);
        if (x.trigger) {
            assert(signal.seq == x.seq && signal.holdUs == x.holdUs);
            assert(tv126Current(&signal, now, 0));
            assert(!tv126Current(&signal, now + 600*ms, 0));
            assert(!tv126Current(&signal, now, signal.reservedNs / ms));
            assert(!tv126Current(&signal, now, now / ms - 1));
            assert(tv126Current(&signal, now, signal.reservedNs / ms - 1));
        }
        if (x.seq==829) assert(tv126Limited(&d, now));
        assert(!tv126Take(&d, now).sampleNs);
    }
}
static void testValidation() {
    TV126Delivery d{};
    auto observe = [&](uint64_t t, uint64_t elapsed, uint32_t hold,
                       bool enabled=true, bool refresh=false) {
        tv126Observe(&d, enabled, 0, t*ms, elapsed*ms, hold, refresh);
        return tv126Limited(&d,t*ms);
    };
    assert(!observe(1000,736,4391)); // slow round trip alone
    assert(!observe(1010,736,4391));
    assert(!observe(1020,200,0));
    assert(!observe(1030,200,UINT32_MAX));
    assert(!observe(1040,2001,150000));
    assert(!observe(3400,2001,150000));
    assert(!observe(1050,98,105000));
    assert(!observe(1060,200,150000,false));
    assert(!observe(1070,200,150000,true,true));
    assert(!observe(1080,79,55000));
    assert(!observe(1090,80,50000));
    assert(!observe(1490,80,50000)); // first strike expired
    assert(observe(1889,80,50000));
    assert(tv126Limited(&d,2488*ms));
    assert(!tv126Limited(&d,2489*ms));
    assert(!tv126Take(&d,2489*ms).sampleNs); // an idle screen
    assert(observe(2900,100,100000));
    assert(!observe(2950,100,100000,true,true));
    assert(!tv126Take(&d,2950*ms).sampleNs);
    assert(observe(3000,100,100000));
    assert(!observe(3050,100,100000,false));
    assert(!tv126Take(&d,3050*ms).sampleNs);
    assert(observe(3100,100,100000));
    assert(tv126Take(&d,3101*ms).sampleNs == 3100*ms); // sequence wrapped to 0
    assert(observe(4050,100,100000) && !tv126Take(&d,4050*ms).sampleNs);
    assert(observe(4100,100,100000) && tv126Take(&d,4100*ms).sampleNs);
    TV121Push p{};
    p.offered = true;
    for (unsigned i = 0; i<3; ++i) assert(tv121Reserve(&p,true,i==0,(4100+i)*ms));
    assert(tv122Due(&p,4200*ms));
    p.delivery = d;
    assert(!tv122Due(&p,4200*ms));
    tv121Stop(&p);
    assert(!p.delivery.pressureNs && !p.delivery.lastSignalNs && !p.blocked);
}
static void testRate() {
    TV117Rate s{};
    assert(tv117Observe(s,true,1000,36910,1,1) == 3000000);
    assert(tv117Observe(s,true,1330,8000,1,1,true) == 2750000);
    assert(tv117Observe(s,true,1450,8000,1,1,true) == 2750000);
    assert(!s.strikeMs && !s.goodFrames);
    assert(tv117Observe(s,true,2400,85000,120,1,true) == 2500000);
    for (unsigned i=0; i<8; ++i) tv117Observe(s,true,3500+i*1000,1000,1,2,true);
    assert(s.bps == TV117Floor);
    for (unsigned i=0; i<100; ++i) tv117Observe(s,true,11000+i*20,12000,1,2);
    assert(s.bps==TV117Floor);
    assert(tv117Observe(s,true,13000,12000,1,2) == TV117Floor+250000);
    for (unsigned i=0; i<660; ++i) tv117Observe(s,true,13020+i*20,12000,1,2);
    assert(s.bps==TV117FullRate);
    assert(tv117Observe(s,false,27000,60000,150,250,true)==TV117FullRate);
    assert(!s.busyMs);
}
static void testTcp() {
    TV121Push p={};
    p.offered=p.running=true;
    // A large current send buffer is insufficient, even with a nonzero cumulative counter.
    assert(!tv129Feedback(&p,true,1,1000*ms,35*ms,4500,0,61389,53,731678));
    assert(!tv129Feedback(&p,true,2,1100*ms,100*ms,4500,970*ms,0,53,732000)); // stamp predates reserve
    assert(!tv129Feedback(&p,true,3,1200*ms,120*ms,4500,1175*ms,98304,53,732000)); // slow encoder
    assert(!tv129Feedback(&p,true,4,1300*ms,110*ms,4500,1200*ms,0,53,732000)); // no backlog
    assert(!tv129Feedback(&p,true,5,1400*ms,110*ms,4500,1300*ms,98304,6,732000)); // no corroboration
    assert(tv129Feedback(&p,true,6,1500*ms,110*ms,4500,1400*ms,98304,6,733448));
    assert(tv129Limited(&p,1501*ms));
    TV126Signal signal=tv126Take(&p.delivery,1501*ms);
    assert(signal.seq==6 && signal.tcp && tv126Current(&signal,1501*ms,0));
    assert(!tv126Current(&signal,1501*ms,1450));
    assert(tv129Feedback(&p,true,7,1510*ms,120*ms,8800,1410*ms,70000,53,733448));
    assert(!tv126Take(&p.delivery,1511*ms).sampleNs); // one burst, one rate decision
    assert(!tv129Limited(&p,2200*ms));
    assert(!tv129Feedback(&p,true,8,2250*ms,120*ms,4700,2150*ms,98304,6,100)); // reset counter
    assert(tv129Feedback(&p,false,9,2800*ms,120*ms,4700,2700*ms,98304,53,100));
    assert(tv129Limited(&p,2801*ms) && !tv126Take(&p.delivery,2801*ms).sampleNs); // fixed rate
    p.pending=3;
    p.reservedNs[0]=2710*ms;
    p.reservedNs[2]=2760*ms;
    assert(!tv122Due(&p,2801*ms));
    tv121Stop(&p);
    assert(!tv129Limited(&p,2801*ms) && !p.link.sampleNs);
}
// The receiver and server have independent clocks. Feed only durations back.
static void testAckPolicy() {
    TV121Push p{};
    p.offered = true;
    p.last = UINT32_MAX-1;
    auto send = [&](uint64_t now, unsigned bytes, bool idr=false) {
        assert(tv121Reserve(&p,true,!p.running,now*ms));
        tv130Stamp(&p,p.last,(now+16)*ms,bytes,idr);
    };
    auto release = [&](uint64_t now, unsigned hold, bool refresh=false) {
        uint64_t age;
        auto seq = uint32_t(p.last-p.pending+1u);
        assert(tv121Release(&p,seq,now*ms,&age));
        tv130Observe(&p,true,seq,now*ms,age,hold,refresh);
        return tv126Take(&p.delivery,now*ms).sampleNs!=0;
    };
    send(1000,5792);
    send(1020,65000);
    send(1040,16000);
    assert(!release(1486,123251)); // isolated small stalled frame
    assert(tv129Limited(&p,1486*ms));
    assert(release(1510,141000)); // large inter frame after wrap
    assert(!release(1511,5300));
    tv121Stop(&p);
    send(2000,244094,true);
    assert(!release(2190,143248)); // one periodic IDR
    send(2200,24236);
    assert(release(2410,174738));  // sustained receiver pressure
    send(2420,24236);
    assert(!release(2560,158000)); // invalid hold
    send(2600,90000);
    assert(!release(2750,118000,true));
    assert(!tv129Limited(&p,2750*ms));
    send(2800,80000);
    assert(release(3000,124000,false));
    tv121Stop(&p);
    send(3100,2000);
    assert(!release(3580,123251));
    assert(tv129Feedback(&p,true,p.last,3580*ms,480*ms,123251,3116*ms,70000,53,0));
    assert(tv126Take(&p.delivery,3580*ms).tcp); // independent TCP evidence
    tv121Stop(&p);
    send(4000,20000);
    send(4020,10000);
    p.delivery.pressureNs=4040*ms;
    p.blocked=true;
    assert(!tv122Grant(&p,4055*ms,0));
    assert(!tv122Grant(&p,4090*ms,-1));
    assert(!tv122Grant(&p,4090*ms,1));
    p.link.pressureNs=4070*ms;
    assert(!tv122Grant(&p,4090*ms,0));
    p.link.pressureNs=0;
    assert(tv122Grant(&p,4090*ms,0));
    assert(!tv122Grant(&p,4091*ms,0));
    send(4092,12000);
    assert(p.pending==3 && !p.extra && !p.resumedNs);
    assert(!tv122Grant(&p,4200*ms,0));
    assert(!release(4200,7000));
    assert(!tv122Grant(&p,4220*ms,0));
    tv121Stop(&p);
    send(5000,10000);
    send(5017,12000);
    send(5034,9500);
    p.blocked=true;
    assert(!tv122Grant(&p,5060*ms,0)); // latest just written
    assert(tv122Grant(&p,5075*ms,0));
    assert(!release(5076,6000) && !p.extra); // raced real feedback
    send(5077,10000);
    assert(p.pending==3 && !tv122Grant(&p,5200*ms,0));
    tv121Stop(&p);
    send(6000,13000);
    send(6020,9000);
    p.blocked=true;
    p.delivery.pressureNs=6040*ms;
    p.refreshDue=true;
    assert(!tv122Grant(&p,6100*ms,0));
    p.refreshDue=false;
    assert(!tv122Grant(&p,6400*ms,0));
    tv121Stop(&p);
    send(7000,15000);
    send(7020,80000);
    p.blocked=true;
    p.delivery.pressureNs=7050*ms;
    assert(!tv122Grant(&p,7100*ms,0)); // last body is too large
    tv121Stop(&p);
    send(7200,4300);
    send(7220,8100,true);
    p.blocked=true;
    p.delivery.pressureNs=7250*ms;
    assert(!tv122Grant(&p,7300*ms,0)); // key frame still pending
    tv121Stop(&p);
    send(7400,1700);
    send(7420,7300);
    p.blocked=true;
    p.delivery.pressureNs=7450*ms;
    assert(tv122Grant(&p,7500*ms,0));
    assert(!release(7501,9500) && !p.extra);
    send(7502,9000);
    assert(p.pending==2 && !tv122Grant(&p,7600*ms,0));
    tv121Stop(&p);
    TV117Rate r{};
    assert(tv117Observe(r,true,1000,100000,1,0,false,10000000,true)==10000000);
    assert(tv117Observe(r,true,1400,2200,1,327,false,10000000,true)==10000000);
    assert(tv117Observe(r,true,1500,65000,105,1,false,10000000,true)==7500000);
    assert(tv117Observe(r,false,1700,65000,150,300,true,10000000,true)==10000000);
    puts("PASS TVP1: matched delays, IDR isolation, bounded wake, ACK races, reset, fixed rate");
}

#include <initializer_list>
// A slow ACK must not consume an already nearly complete recovery interval.
static void testQueueGuard() {
    auto start = [](bool key=false) {
        TV121Push p{};
        p.offered=true;
        p.last=UINT32_MAX-1;
        for (unsigned i=0;i<3;i++) {
            assert(tv121Reserve(&p,true,i==0,(1000+i*20)*ms));
            tv130Stamp(&p,p.last,(1016+i*20)*ms,14000,key && i==1);
        }
        p.blocked=true;
        return p;
    };
    TV121Push p=start();
    assert(!tv131Due(&p,1070*ms)); // newest still in normal flight
    assert(tv131Due(&p,1080*ms));
    assert(!tv131Probe(&p,1080*ms,31000));
    assert(!tv131Probe(&p,1088*ms,31000));
    assert(tv131Probe(&p,1096*ms,31000));
    assert(tv129Limited(&p,1096*ms) && !tv129Limited(&p,1346*ms));
    assert(!tv122Grant(&p,1097*ms,31000));
    TV121Push draining=p;
    uint64_t age;
    assert(tv121Release(&draining,UINT32_MAX,1100*ms,&age));
    assert(!tv129Feedback(&draining,true,UINT32_MAX,1100*ms,age,4500,1016*ms,10,35,0));
    assert(tv129Limited(&draining,1100*ms));
    assert(tv121Release(&draining,0,1120*ms,&age));
    assert(!tv129Feedback(&draining,true,0,1120*ms,age,4500,1036*ms,0,35,0));
    assert(!tv129Limited(&draining,1120*ms) && !draining.extra);
    assert(tv126Take(&draining.delivery,1120*ms).stalledBytes==31000);
    const auto signal=tv126Take(&p.delivery,1099*ms);
    assert(signal.tcp && signal.stalledBytes==31000 && signal.seq==UINT32_MAX);
    assert(!signal.holdUs && !tv126Take(&p.delivery,1099*ms).sampleNs);
    assert(tv126Current(&signal,1099*ms,999) && !tv126Current(&signal,1099*ms,1000));
    // A delayed ACK from the same burst cannot cut again.
    tv126Observe(&p.delivery,true,0,1150*ms,130*ms,105000,false);
    assert(!tv126Take(&p.delivery,1150*ms).sampleNs);
    tv126Observe(&p.delivery,true,2,2150*ms,130*ms,105000,false);
    const auto later=tv126Take(&p.delivery,2150*ms);
    assert(later.sampleNs && !later.stalledBytes && !later.tcp);
    tv121Stop(&p);
    assert(!tv129Limited(&p,1100*ms) && !p.stall.sampleNs);
    for (int type=0;type<10;++type) {
        p=start(type==0);
        if(type==1) p.refreshDue=true;
        if(type==2) p.writeNs[UINT32_MAX%TV122Slots]=0;
        if(type==3) p.blocked=false;
        if(type==4) p.extra=true;
        if(type==5) p.draining=true;
        if(type==6) p.writeNs[1]=1096*ms;
        if(type==7) p.writeNs[0]=0;
        if(type==8) p.running=false;
        if(type==9) p.offered=false;
        assert(!tv131Probe(&p,1080*ms,32000));
        assert(!tv131Probe(&p,1096*ms,32000));
        assert(!p.delivery.queued.sampleNs);
    }
    p=start();
    assert(!tv131Probe(&p,1080*ms,42000));
    assert(!tv131Probe(&p,1096*ms,30000)); // draining
    assert(!tv131Probe(&p,1112*ms,0));
    assert(!tv131Probe(&p,1128*ms,30000));
    assert(!tv131Probe(&p,1144*ms,-1));
    assert(!tv131Probe(&p,1160*ms,30000));
    assert(!tv131Probe(&p,1250*ms,30000)); // expired
    uint64_t elapsed;
    assert(tv121Release(&p,UINT32_MAX,1251*ms,&elapsed));
    assert(!tv131Probe(&p,1266*ms,30000)); // progress resets the pair
    assert(tv131Probe(&p,1282*ms,30000));
    assert(!tv131Probe(&p,1510*ms,30000));
    assert(!tv131Probe(&p,1526*ms,30000)); // stale
    p=start();
    for(unsigned i=0;i<10;i++)
        assert(!tv131Probe(&p,(1080+i*17)*ms,16000));
    // A pending signal is never overwritten by a second source.
    tv126Observe(&p.delivery,true,7,1250*ms,130*ms,105000,false);
    assert(!tv131Probe(&p,1250*ms,31000));
    assert(!tv131Probe(&p,1267*ms,31000));
    assert(tv126Take(&p.delivery,1270*ms).seq==7);
    TV117Rate r{};
    r.bps=4750000;
    for (unsigned i=0;i<99;i++)
        assert(tv117Observe(r,true,1000+i*20,7000,1,0,false,10000000,true)==4750000);
    for (unsigned wait : {103u,0u,0u}) {
        const auto now=r.lastMs+(wait?110:20);
        assert(tv117Observe(r,true,now,7000,1,wait,false,10000000,true)==4750000);
    }
    r.goodFrames=110;
    r.stableMs=1000;
    assert(tv117Observe(r,true,3190,5000,1,0,false,10000000,true,true)==4750000);
    assert(!r.goodFrames && !r.stableMs);
    assert(tv131Backoff(r,3200)==3500000 && r.changedMs==3200 && !r.goodFrames);
    assert(tv131Backoff(r,3699)==3500000 && r.changedMs==3200);
    assert(tv131Backoff(r,3700)==3000000 && tv131Backoff(r,4700)==3000000);
    assert(tv131Backoff(r,4600)==3000000);
    puts("PASS V10.31 queue guard, sequence wrap, drain, progress, recovery and burst suppression");
}

static void testEarlyWake() {
    TV121Push p{};
    p.offered=true;
    p.last=UINT32_MAX-1;
    for (unsigned i=0;i<3;++i) {
        assert(tv121Reserve(&p,true,!i,(1000+17*i)*ms));
        tv130Stamp(&p,p.last,(1016+17*i)*ms,8192,false);
    }
    p.blocked=true;
    // V10.31 waits through 1069 ms for the last write to age. A
    // drained, small window is eligible one display tick sooner.
    assert(!tv122Grant(&p,1062*ms-1,0));
    assert(!tv122Grant(&p,1062*ms,-1));
    assert(!tv122Grant(&p,1062*ms,1));
    for (unsigned i=0;i<3;++i) {
        unsigned j=(p.last-i)%TV122Slots;
        TV121Push q=p;
        q.idr[j]=true;
        assert(!tv122Grant(&q,1062*ms,0));
        q=p; q.payload[j]++;
        assert(!tv122Grant(&q,1062*ms,0));
        q=p; q.payload[j]=UINT32_MAX;
        assert(!tv122Grant(&q,1062*ms,0));
        q=p; q.writeNs[j]=0;
        assert(!tv122Grant(&q,1062*ms,0));
    }
    TV121Push q=p; q.refreshDue=true;
    assert(!tv122Grant(&q,1062*ms,0));
    q=p; q.blocked=false;
    assert(!tv122Grant(&q,1062*ms,0));
    q=p; q.delivery.pressureNs=1050*ms;
    assert(!tv122Grant(&q,1062*ms,0));
    q=p; q.lastExtraNs=700*ms;
    assert(!tv122Grant(&q,1062*ms,0));
    assert(tv122Grant(&p,1062*ms,0));
    assert(!tv122Grant(&p,1063*ms,0));
    assert(tv121Reserve(&p,true,false,1064*ms));
    assert(p.pending==4 && p.draining && !tv121Reserve(&p,true,false,1065*ms));
    uint64_t elapsed=0;
    assert(!tv121Release(&p,p.last,1066*ms,&elapsed));
    assert(tv121Release(&p,p.last-3,1067*ms,&elapsed));
    assert(!tv122Grant(&p,1068*ms,0));
    tv121Stop(&p);
    assert(!tv122Grant(&p,1069*ms,0));
    puts("PASS early wake on three short inter frames only, empty socket, wrap and drain");
}

static void testGentleRecovery() {
    for (int scenario=0;scenario<5;++scenario) {
        TV117Rate r{};
        r.bps=4000000;
        auto tick=[&](uint64_t now,unsigned wait) {
            return tv117Observe(r,true,now,5000,1,wait,false,10000000,scenario!=3);
        };
        tick(1000,0);
        tick(1100,scenario==1 ? 79 : 80);
        for (unsigned i=1;i<=20;++i) tick(1100+i*20,0);
        tick(1620,scenario==2 ? 79 : 100);
        if (scenario==4) tick(4000,0); // idle cancels history
        unsigned t=scenario==4 ? 4000 : 1620;
        const unsigned step=scenario==0 ? 250000 : 500000;
        for (unsigned i=1;i<=101;++i) tick(t+i*20,0);
        assert(r.bps==4000000+step);
        for (unsigned i=102;i<=303;++i) tick(t+i*20,0);
        assert(r.bps==4000000+2*step+500000);
        assert(tv117Observe(r,false,t+6100,12000,100,200,true,5000000,true)==5000000);
    }
    puts("PASS gentle rate recovery after repeated TVP1 waits, expiry, idle, opt-out");
}

// Replay one complete inter-frame window. Only the timings and byte
// counts matter. The capture path must not grant credit or touch the codec.
static TV121Push lightBurst() {
    TV121Push p{};
    p.offered=true;
    p.last=2979;
    const unsigned bytes[]={6224,4959,4778};
    for (unsigned i=0;i<3;++i) {
        assert(tv121Reserve(&p,true,!i,(1000+17*i)*ms));
        tv130Stamp(&p,p.last,(1015+17*i)*ms,bytes[i],false);
    }
    p.blocked=true;
    return p;
}

static void testSmallQueue() {
    TV121Push p=lightBurst();
    assert(!tv131Probe(&p,1120090000ULL,16069));
    assert(!tv131Probe(&p,1134740000ULL,16069));
    assert(tv131Probe(&p,1151400000ULL,16069));
    assert(!tv122Grant(&p,1152*ms,16069) && p.pending==3 && !p.extra);
    assert(!tv131Probe(&p,1170*ms,16069));
    // First real ACK arrives about half a second after reservation.
    uint64_t dt=0;
    assert(tv121Release(&p,2980,1497450000ULL,&dt));
    assert(tv130Observe(&p,true,2980,1497450000ULL,dt,121170,false));
    assert(!tv129Feedback(&p,true,2980,1497450000ULL,dt,121170,1015*ms,0,14,31210));
    const auto signal=tv126Take(&p.delivery,1505*ms);
    assert(signal.tcp && signal.seq==2980 && signal.stalledBytes==16069);
    assert(tv126Current(&signal,1505*ms,999) && !tv126Current(&signal,1505*ms,1000));
    assert(!tv126Take(&p.delivery,1506*ms).sampleNs);

    for (int bytes : {8192,24575}) {
        p=lightBurst();
        assert(!tv131Probe(&p,1099*ms,bytes));
        assert(!tv131Probe(&p,1100*ms,bytes));
        assert(!tv131Probe(&p,1111*ms,bytes));
        assert(!tv131Probe(&p,1112*ms,bytes));
        assert(!tv131Probe(&p,1123*ms,bytes));
        assert(tv131Probe(&p,1124*ms,bytes));
    }
    for (int other : {-1,0,8191,16068,16070,24576}) {
        p=lightBurst();
        assert(!tv131Probe(&p,1100*ms,16069));
        assert(!tv131Probe(&p,1117*ms,other));
        assert(!tv131Probe(&p,1134*ms,16069));
        assert(!tv131Probe(&p,1151*ms,16069));
        assert(!p.delivery.queued.sampleNs);
    }
    for (int scenario=0;scenario<6;++scenario) {
        p=lightBurst();
        if (scenario==0) p.idr[2980%TV122Slots]=true;
        if (scenario==1) p.refreshDue=true;
        if (scenario==2) p.payload[2982%TV122Slots]=24000;
        if (scenario==3) p.blocked=false;
        if (scenario==4) p.writeNs[2981%TV122Slots]=0;
        int bytes=scenario==5 ? 8191 : 16069;
        for (unsigned i=0;i<5;++i) assert(!tv131Probe(&p,(1100+17*i)*ms,bytes));
        assert(!p.delivery.queued.sampleNs);
    }
    p=lightBurst();
    assert(!tv131Probe(&p,1100*ms,16069));
    assert(!tv131Probe(&p,1134*ms,16069));
    assert(!tv131Probe(&p,1210*ms,16069)); // expired between polls
    assert(!tv131Probe(&p,1244*ms,16069));
    assert(tv121Release(&p,2980,1250*ms,&dt));
    assert(!tv131Probe(&p,1278*ms,16069)); // changed window
    assert(!p.delivery.queued.sampleNs);
    p=lightBurst();
    assert(!tv131Probe(&p,1100*ms,24576));
    assert(tv131Probe(&p,1112*ms,24576)); // preserve the large-queue policy
    puts("PASS small TCP stall, ACK handoff, unchanged bytes, timing, boundaries and exclusions");
}

// A confirmed small backlog starts a fresh recovery interval. Continue
// to honor fixed rates, the high-rate floor and the legacy large path.
static void testSmallQueueRecovery() {
    for (bool small : {true,false}) {
        TV117Rate rate{};
        rate.bps=4500000;
        rate.stableMs=1000;
        rate.goodFrames=100;
        assert(tv131Backoff(rate,3000,small)==3250000);
        assert(!rate.stableMs && !rate.goodFrames);
        auto tick=[&](unsigned now) {
            return tv117Observe(rate,true,now,6000,1,0,false,10000000,true);
        };
        const unsigned end=small ? 6000 : 5000;
        for (unsigned now=3000;now<end;now+=20) assert(tick(now)==3250000);
        assert(tick(end)==(small ? 3500000U : 3750000U));
        assert(tv117Observe(rate,false,end+20,6000,1,0,false,5000000,true)==5000000);
    }
    puts("PASS small queue rate hold and gentle recovery, normal large-queue and fixed rates");
}

int main() {
    testSmallQueueRecovery();
    testSmallQueue();
    testEarlyWake();
    testGentleRecovery();
    testQueueGuard();
    testAckPolicy();
    testTcp();
    testSamples();
    testValidation();
    testRate();
    puts("PASS delivery: selected ACK samples, timing, expiry, recovery, floor, reset");
}
