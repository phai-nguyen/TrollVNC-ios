// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "TV116Half.h"

// Keep the TV116 footprint exactly. With even output sizes, d-1 is odd
// and rounding in tv116Pair is symmetric under reversal of either axis.
static inline bool tv122HalfLayout(size_t sw, size_t sh, size_t dw, size_t dh, int q) {
    if (q < 0 || q > 3 || ((dw | dh) & 1)) return false;
    return tv116NearHalf(sw, q & 1 ? dh : dw) && tv116NearHalf(sh, q & 1 ? dw : dh);
}

// Width and height of the small upright image, before rotating to the wire size.
static inline bool tv122PreScale(const void *src, size_t sw, size_t sh, size_t sb,
                                 void *tmp, size_t capacity, size_t dw, size_t dh, int q) {
    if (!q || !tv122HalfLayout(sw, sh, dw, dh, q) || capacity < dw*dh*4) return false;
    const size_t w = q & 1 ? dh : dw, h = q & 1 ? dw : dh;
    return tv116HalfBGRA(src, sw, sh, sb, tmp, w, h, w*4);
}
