// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <cstdio>
#include <vector>
#include <cstdint>
#include <cmath>
#include "../src/TV116Half.h"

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
int main() {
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
