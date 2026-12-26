// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TVMirrorLab.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include <cstdint>
#include <cstring>
int main() {
    constexpr size_t W=2208,H=1242,B=W*H*4;
    static_assert(B==10969344,"BGRA frame size");
    using namespace TVMirrorLab;
    assert(eligible(true,W,H,B));
    assert(!eligible(false,W,H,B));
    assert(!eligible(true,W,H,B-1));
    assert(!eligible(true,1244,2212,1244*2212*4));
    assert(!eligible(true,1104,622,B));
    assert(!eligible(true,SIZE_MAX,H,B));
    for(size_t pad : {0u,64u,128u}) {
        const size_t pitch=W*4+pad;
        std::vector<uint8_t> src(H*pitch,0xcd), expected(B), result(B+2,0x2a);
        for(size_t y=0;y<H;y++) for(size_t x=0;x<4*W;x++)
            expected[4*W*y+x]=src[pitch*y+x]=uint8_t((x*13+y*53)%251);
        uint8_t *dst=result.data()+1;
        assert(copyOrCheck(dst,src.data(),pitch,W,H,false)==Copied);
        assert(result.front()==0x2a && result.back()==0x2a);
        assert(!memcmp(expected.data(),dst,B));
        assert(copyOrCheck(dst,src.data(),pitch,W,H,true)==Verified);
        dst[B-1]^=1;
        assert(copyOrCheck(dst,src.data(),pitch,W,H,true)==Repaired);
        assert(!memcmp(expected.data(),dst,B));
        assert(copyOrCheck(dst,src.data(),4*W-1,W,H,false)==Invalid);
        assert(copyOrCheck(dst,nullptr,pitch,W,H,true)==Invalid);
        assert(copyOrCheck(nullptr,src.data(),pitch,W,H,true)==Invalid);
        assert(copyOrCheck(dst,src.data(),pitch,0,H,false)==Invalid);
        assert(copyOrCheck(dst,src.data(),SIZE_MAX,W,H,true)==Invalid);
    }
    puts("PASS: 2208x1242, padded rows, guard bytes, last-pixel error repair and invalid input");
}
