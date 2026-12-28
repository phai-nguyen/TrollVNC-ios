// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

// Per encoder under sendMutex. No timer, sleep, synthetic frame or PTS change.
// The input thread assigns a trial before the encoding result is known.
namespace tv141 {
constexpr uint64_t ms=1000000ULL;
struct Hint {
    bool allowed;
    uint64_t move;
    unsigned trial;
    uint64_t previous;
};
struct Decision {
    uint64_t move;
    unsigned trial,pos;
    bool due,force,defer,pay;
};
struct Gate {
    uint64_t seen,begin;
    unsigned position,trial;
    bool pending;
    Decision plan(uint64_t now,uint64_t last,bool refresh,bool due,Hint h) {
        const bool mandatory=refresh || !last || now<last;
        Decision d{0,0,0,due,due||mandatory,false,false};
        const bool active=h.allowed && h.trial && h.move;
        const bool fresh=active && h.move!=seen;
        if (fresh && !pending) {
            seen=h.move; begin=now; position=0; trial=h.trial;
        }
        // A missing/replaced mark ends the trace. Never renumber later
        // frames across a hole or attach a new gesture to the old tail.
        if (seen && !pending && (!active || h.move!=seen)) position=16;
        if (seen && position<16 && (pending || (active && h.move==seen && now>=begin && now-begin<1000*ms))) {
            d.move=seen; d.trial=trial; d.pos=++position;
        }
        if (pending) {
            // Honor the debt even if the adaptive busy indication changes.
            // The next actual frame pays it when the display stopped moving.
            if (mandatory || !active || h.move!=seen || h.trial!=trial ||
                !d.pos || d.pos>8 || now<begin || now-begin>=200*ms) {
                d.pay=true; d.force=true;
                if (!active || h.move!=seen) position=16;
            } else {
                d.defer=true; d.force=false;
            }
        } else if (fresh && due && !mandatory && (trial%4==2 || trial%4==3) &&
                   h.previous && now>=h.previous && now-h.previous>=900*ms &&
                   now-last<10000*ms) {
            pending=true; d.force=false; d.defer=true;
        }
        return d;
    }
    // Called once per successful output, never between two drop attempts.
    void finish(bool idr) { if (idr) pending=false; }
};
}
