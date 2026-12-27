// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#ifndef TV138_EARLY
#define TV138_EARLY 1
#endif

// Only the capture thread calls these. A successful open lends the last
// completed image, never the screen surface being inspected or drawn.
extern bool tv138Open(bool early);
extern void tv138RenderBoundary(bool alreadyOpen);
extern void tv136EndRender(void);

namespace tv138 {
class Capture {
    bool lent;
public:
    Capture() : lent(TV138_EARLY && tv138Open(true)) {}
    Capture(const Capture&)=delete;
    Capture& operator=(const Capture&)=delete;
    void direct() {
        tv138RenderBoundary(lent);
        if (!lent) lent=tv138Open(false);
    }
    void finish() {
        if (lent) {
            tv136EndRender();
            lent=false;
        }
    }
    ~Capture() { finish(); } // also balance an unchanged dirty counter
};
}
