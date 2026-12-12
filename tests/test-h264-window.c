// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV115Window.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    TV115Window w;
    memset(&w, 0, sizeof(w));
    tv115Record(&w, true, true, true);
    assert(!tv115Take(&w, true) && !w.tagged);
    w.offered = true;
    w.incoming.id = 0x01020304;
    w.incoming.receivedNs = 100;
    tv115Record(&w, true, true, true);
    ++w.incoming.id;
    tv115Record(&w, true, true, false);
    assert(tv115Take(&w, true) && w.active.id == 0x01020304 && w.count == 1);
    const uint8_t original[] = {0,0,0,1};
    const uint8_t expected[] = {0,0,0,2,1,2,3,4,0,1,2,3,0xd4,0x56,0x57,0x32};
    uint8_t out[16];
    uint32_t us = 0;
    assert(tv115Prefix(&w, original, 4, 100 + 0x010203ULL * 1000, out, &us));
    assert(us == 0x010203 && !memcmp(out, expected, sizeof(out)) && original[3] == 1);
    assert(!tv115Prefix(&w, original, 3, 100, out, &us));
    assert(tv115Prefix(&w, original, 4, UINT64_MAX, out, &us) && us == UINT32_MAX);
    assert(!tv115Take(&w, true) && w.tagged && w.active.id == 0x01020305 && !w.count);
    assert(!tv115Take(&w, true) && !w.tagged);
    for (unsigned i = 0; i < 20000; ++i) {
        w.incoming.id = i;
        tv115Record(&w, true, true, i == 0);
        assert(w.count <= 2);
    }
    assert(tv115Take(&w, true) && w.active.id == 0);
    assert(!tv115Take(&w, true) && w.active.id == 19999);
    tv115Record(&w, true, true, true);
    tv115Record(&w, true, true, false);
    tv115Record(&w, true, false, false);
    assert(w.count == 1);
    tv115Record(&w, false, true, false);
    assert(w.count == 0);
    tv115Record(&w, true, true, false);
    assert(w.count == 0);
    tv115Record(&w, true, true, true);
    tv115Record(&w, true, true, false);
    assert(!tv115Take(&w, false) && !w.count && !w.tagged);
    puts("TVW2 queue, bounded burst, refresh, partial, fallback and prefix PASS");
    return 0;
}
