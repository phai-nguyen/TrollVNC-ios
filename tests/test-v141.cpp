// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV141Key.h"
#include "../src/TV117Rate.h"
#include <cassert>
#include <cstdio>
#include <type_traits>
using namespace tv141;
int main(){
    static_assert(std::is_trivial<Gate>::value,"encoder must stay zero-initializable");
    constexpr uint64_t t=6700*ms, key=500*ms;
    TV117Rate rate{};
    assert(tv120KeyDue(rate,t,key,4,true,false,0));
    assert(!tv120KeyDue(rate,t,key,4,true,false,70));
    for(unsigned j=1;j<=8;j++){
        Gate g{};
        const bool b=(j%4==2 || j%4==3);
        Hint h{true,24,j,t-6000*ms};
        for(unsigned n=1;n<=16;n++){
            auto d=g.plan(t+(n-1)*17*ms,key,false,n<=9 && (n==1||b),h);
            assert(d.move==24 && d.pos==n && d.trial==j);
            assert(d.defer==(b && n<=8));
            assert(d.force==(b ? n==9 : n==1));
            assert(d.pay==(b && n==9));
            g.finish(d.force);
        }
        assert(!g.plan(t+280*ms,key,false,false,h).pos);
        assert(!g.plan(t+300*ms,key,false,false,h).pos);
    }
    Hint h{true,20,2,t-5100*ms};
    for(unsigned i=0;i<7;i++) {
        Gate g{};
        auto d=g.plan(t,key,false,true,h);
        assert(!d.force && d.defer);
        g.finish(i==0);
        Hint z=h;
        if (i==1)z.allowed=false;
        if (i==2)z.move++;
        if (i==3)z={};
        auto e=g.plan(t+(i==4 ? 200 : i==5 ? 10000 : 10)*ms,key,i==6,false,z);
        assert(e.force==(i!=0) && !e.defer);
        assert(!e.pay || e.force);
    }
    for(unsigned i=0;i<8;i++) {
        Gate g{};
        Hint z=h;
        if (i==0)z.allowed=false;
        if (i==1)z.previous=t-899*ms;
        if (i==2)z.previous=t+1;
        if (i==3)z.move=0;
        if (i==4)z.trial=0;
        if (i==5)z.previous=0;
        auto d=g.plan(t,i==6?0:key,i==7,true,z);
        assert(d.force && !d.defer);
    }
    Gate c{};
    assert(!c.plan(t,key,false,false,h).force);
    assert(c.plan(t+20*ms,key,false,true,h).force); // no late start mid-gesture
    Gate z{};
    assert(z.plan(10600*ms,key,false,true,h).force);
    assert(!z.plan(10700*ms,key,false,false,{}).force);
    Gate b{};
    assert(b.plan(t,key,false,true,h).defer);
    b.finish(false);
    assert(b.plan(t+199*ms,key,false,false,h).defer);
    assert(b.plan(t+200*ms,key,false,false,h).force);
    Gate lost{};
    assert(lost.plan(t,key,false,false,h).pos==1);
    assert(!lost.plan(t+ms,key,false,false,{}).pos);
    assert(!lost.plan(t+2*ms,key,false,true,h).pos);
    Gate automatic{};
    assert(automatic.plan(t,key,false,true,h).defer);
    automatic.finish(true);
    for(unsigned step=1;step<16;step++) {
        auto d=automatic.plan(t+20*step*ms,t,false,false,h);
        assert(!d.force && !d.pay && !d.defer && d.pos==step+1);
    }
    puts("PASS V10.41 ABBA 8/200, 16 positions, never defer refresh, expiry, interruption, spontaneous IDR, no re-arm");
}
