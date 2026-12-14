// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <cstdio>
#include <vector>
#include <cstdint>
#include <cmath>
#include "../src/TV122Geometry.h"

// Compare every channel to a separate scalar reference, including odd strides,
// unaligned starts, the last row/column and the pixels after each SIMD run.
static void check(unsigned sw, unsigned sh, unsigned dw, unsigned dh) {
    const size_t sb = sw * 4 + 13, db = dw * 4 + 7;
    std::vector<uint8_t> src(1 + sb * sh), out(1 + db * dh, 0xA5), ref(out);
    uint32_t state = 42;
    for (auto &b : src) {
        state = state * 1664525u + 1013904223u;
        b = state >> 24;
    }
    assert(tv116HalfBGRA(src.data()+1, sw, sh, sb, out.data()+1, dw, dh, db));
    for (unsigned y=0; y<dh; ++y) for (unsigned x=0; x<dw; ++x) {
        size_t sx = std::lround(double(x) * (sw-2) / (dw-1));
        size_t sy = std::lround(double(y) * (sh-2) / (dh-1));
        for (size_t c=0; c<4; ++c) {
            auto p = src.data()+1+sy*sb+4*sx+c;
            ref[1+y*db+4*x+c] = (p[0]+p[4]+p[sb]+p[sb+4]+2)/4;
        }
    }
    assert(out==ref);
}
// Compare the legacy full-size rotation before scaling with the small
// CPU rotation and the inverse 2x2 texture coordinates used by Metal.
static void checkTurn(unsigned sw, unsigned sh, unsigned dw, unsigned dh, int q) {
    const unsigned rw = (q&1) ? sh : sw, rh = (q&1) ? sw : sh;
    const unsigned uw = (q&1) ? dh : dw, uh = (q&1) ? dw : dh;
    const size_t stride = sw*4+16;
    std::vector<uint8_t> src(stride*sh), rotated(rw*rh*4), small(dw*dh*4), reference(dw*dh*4);
    uint32_t state = 346;
    for (auto &b : src) { state = 1664525u*state+1013904223u; b=state>>24; }
    for (unsigned y=0;y<sh;++y) for (unsigned x=0;x<sw;++x) {
        const unsigned a = q==1 ? sh-1-y : q==2 ? sw-1-x : q==3 ? y : x;
        const unsigned b = q==1 ? x : q==2 ? sh-1-y : q==3 ? sw-1-x : y;
        for (unsigned c=0;c<4;++c) rotated[4*(b*rw+a)+c]=src[stride*y+4*x+c];
    }
    assert(tv116HalfBGRA(rotated.data(),rw,rh,rw*4,reference.data(),dw,dh,dw*4));
    assert(tv122HalfLayout(sw,sh,dw,dh,q));
    assert(!tv122PreScale(src.data(),sw,sh,stride,small.data(),small.size()-1,dw,dh,q));
    if (q) assert(tv122PreScale(src.data(),sw,sh,stride,small.data(),small.size(),dw,dh,q));
    for (unsigned y=0;y<dh;++y) for (unsigned x=0;x<dw;++x) {
        const unsigned u=q==1 ? y : q==2 ? dw-1-x : q==3 ? dh-1-y : x;
        const unsigned v=q==1 ? dw-1-x : q==2 ? dh-1-y : q==3 ? x : y;
        const auto *p=src.data()+tv116Pair(v,sh,uh)*stride+tv116Pair(u,sw,uw)*4;
        for (unsigned c=0;c<4;c++) {
            auto ref=reference[4*(y*dw+x)+c];
            assert((p[c]+p[c+4]+p[stride+c]+p[stride+c+4]+2)/4==ref);
            if (q) assert(small[4*(v*uw+u)+c]==ref);
        }
    }
}
int main() {
    assert(!tv122HalfLayout(1242,2208,627,1116,0));
    assert(!tv122HalfLayout(1242,2208,1112,626,0));
    assert(!tv122HalfLayout(1242,2208,628,1116,4));
    for (int q=0;q<4;++q) {
        checkTurn(1242,2208,q&1?1112:628,q&1?626:1116,q);
        checkTurn(63,95,q&1?48:32,q&1?32:48,q);
    }
    for (int sum=0;sum<=1020;sum++)
        assert(int(std::floor(sum/255.0f*63.75f+0.5001f))==(sum+2)/4);
    puts("PASS small rotation and GPU coordinate model, all 4 rotations against full BGRA reference");
    check(1242,2208,628,1116);
    check(2208,1242,1116,628);
    check(1256,2232,628,1116);
    check(1080,1920,540,960);
    check(63,95,32,48);
    for (unsigned n=2; n<65; ++n) check(2*n, 10, n, 5);
    uint8_t sentinel=42;
    assert(!tv116HalfBGRA(&sentinel,100,100,400,&sentinel,80,80,320));
    assert(!tv116HalfBGRA(&sentinel,100,100,400,&sentinel,49,50,196));
    assert(!tv116HalfBGRA(&sentinel,100,100,399,&sentinel,50,50,200));
    assert(!tv116HalfBGRA(&sentinel,100,100,400,&sentinel,50,50,199));
    assert(!tv116HalfBGRA(&sentinel,2,2,8,&sentinel,1,1,4));
    assert(!tv116HalfBGRA(nullptr,10,10,40,&sentinel,5,5,20));
    assert(sentinel==42);
    puts("PASS BGRA half scale: portrait, landscape, odd strides, tails and fallback");
}
