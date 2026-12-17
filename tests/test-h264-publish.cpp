// SPDX-License-Identifier: GPL-2.0-only
#include "../src/TV114Publish.h"
#include <cassert>
#include <initializer_list>
#include <cstdio>

int main() {
    TV129Wake wake;
    assert(!wake.take());
    wake.request();
    assert(wake.take());
    wake.request();
    assert(!wake.take()); // A queued wake already covers the new offer.
    wake.arrived();
    assert(!wake.take());
    wake.request();
    wake.cancel();
    assert(!wake.take());
    TV114Publish slot;
    assert(!slot.valid(1) && slot.retry() == 0);
    unsigned latest = 0, published = 0, timers = 0, replaced = 0;
    // Slow writer. Repeated capture must neither build a queue nor lose
    // the final change when the display becomes idle before the writer returns.
    for (unsigned i = 1; i <= 10000; ++i) {
        if (slot.invalidate()) ++replaced;
        latest = i;
        slot.offer(7);
        if (slot.retry()) ++timers;
    }
    assert(timers == 1 && replaced == 9999 && slot.valid(7));
    for (unsigned ms : {4u, 8u, 8u}) {
        slot.timer = false;
        assert(slot.retry() == ms && !slot.retry());
    }
    slot.timer = false;
    if (slot.valid(7)) { published = latest; slot.complete(); }
    assert(published == 10000 && !slot.pending && !slot.retry());
    slot.offer(7);
    assert(slot.retry() == 2);
    assert(!slot.valid(8)); // Viewer changed.
    slot.invalidate();      // Rotation before the retry.
    assert(!slot.valid(7));
    slot.offer(8);
    assert(slot.retry() == 0); // Existing callback serves the new offer.
    slot.complete();           // A display tick already published it.
    slot.timer = false;
    assert(!slot.valid(8) && !slot.retry());
    assert(tv114KeySeconds(30, true) == 2 && tv114KeySeconds(60, false) == 2);
    assert(tv114KeySeconds(60, true) == 4);
    assert(tv114NeedKey(1, 0, 4, false));
    assert(!tv114NeedKey(4000000000ULL, 1, 4, false));
    assert(tv114NeedKey(4000000001ULL, 1, 4, false));
    assert(tv114NeedKey(2, 1, 4, true));
    std::puts("H.264 publish and recovery PASS");
}
