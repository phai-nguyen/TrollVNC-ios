// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV115Window.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    TV115Window w = {0};
    uint8_t src[] = {0,0,0,1}, out[16];
    uint32_t service = 0;
    w.offered = true;
    w.incoming.id = 1;
    tv115Record(&w,true,true,true);
    tv115Take(&w,true);
    assert(tv115Prefix(&w,src,sizeof(src),5000,out,&service));
    assert(out[15]=='2' && service==5);
    w.sourceOffered = true;
    ++w.incoming.id;
    tv115Record(&w,true,true,true);
    tv115Take(&w,true);
    assert(tv115Prefix(&w,src,sizeof(src),9000,out,&service));
    const uint8_t extension[]={0xd4,0x53,0x52,0x31};
    assert(!memcmp(out+12,extension,4) && service==9 && out[7]==2);
    uint32_t token=0;
    const uint8_t start[]={'S','1',1,0,0,0,7};
    const uint8_t stop[]={'S','1',0,0,0,0,7};
    assert(tv119DecodeSource(start,&token) && token==15);
    assert(tv119DecodeSource(stop,&token) && token==14);
    const uint8_t zero[]={'S','1',1,0,0,0,0};
    const uint8_t wrong[]={'X','1',1,0,0,0,7};
    const uint8_t invalid[]={'S','1',8,0,0,0,7};
    assert(!tv119DecodeSource(zero,&token) && !tv119DecodeSource(wrong,&token));
    assert(!tv119DecodeSource(invalid,&token));
    w.sourceOffered=false;
    tv115Record(&w,true,true,true);
    tv115Take(&w,true);
    assert(tv115Prefix(&w,src,sizeof(src),9000,out,&service) && out[15]=='2');
    puts("PASS source opt-in, old window tag, frame identity, start and stop");
    return 0;
}
