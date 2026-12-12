// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

// Average 2x2 BGRA blocks in a single pass. Alignment can make the destination
// slightly wider/taller than half. Distribute overlapping pairs evenly so every
// row and column, including the right and bottom edges, contributes.
static inline bool tv116NearHalf(size_t src, size_t dst) {
    return dst >= 2 && dst <= 4096 && src <= 2*dst && 2*dst - src <= dst/32;
}
static inline size_t tv116Pair(size_t i, size_t src, size_t dst) {
    return (i*(src-2) + (dst-1)/2) / (dst-1);
}

static inline void tv116Row(const uint8_t *a, const uint8_t *b, uint8_t *d, size_t n) {
#if defined(__ARM_NEON)
    for (; n >= 8; n -= 8, a += 64, b += 64, d += 32) {
        const uint8x16x4_t top = vld4q_u8(a), bottom = vld4q_u8(b);
        uint8x8x4_t out;
        for (unsigned c = 0; c < 4; ++c) {
            const uint16x8_t sums = vpadalq_u8(vpaddlq_u8(top.val[c]), bottom.val[c]);
            out.val[c] = vrshrn_n_u16(sums, 2);
        }
        vst4_u8(d, out);
    }
#endif
    for (; n; --n, a += 8, b += 8, d += 4)
        for (unsigned c = 0; c < 4; ++c)
            d[c] = (a[c] + a[c+4] + b[c] + b[c+4] + 2) / 4;
}

// Distinct, locked source and back buffer. Unsupported layouts are left
// untouched for the existing vImage scaler. No per-frame heap allocations.
static inline bool tv116HalfBGRA(const void *src, size_t sw, size_t sh, size_t sb,
                                 void *dst, size_t dw, size_t dh, size_t db) {
    if (!src || !dst || !tv116NearHalf(sw,dw) || !tv116NearHalf(sh,dh) ||
        sb < 4*sw || db < 4*dw || sb > SIZE_MAX / sh || db > SIZE_MAX / dh) return false;
    // Each overlapping source column adds one run. At most 4096/32 + 1 runs.
    struct Run { size_t start, count; } runs[129];
    size_t count = 0;
    for (size_t x = 0; x < dw; ++x) {
        const size_t left = tv116Pair(x,sw,dw);
        if (!x || left != runs[count-1].start + 2*runs[count-1].count) {
            if (count == 129) return false;
            runs[count++] = {left, 1};
        } else {
            ++runs[count-1].count;
        }
    }
    for (size_t y = 0; y < dh; ++y) {
        const auto *line = static_cast<const uint8_t *>(src) + tv116Pair(y,sh,dh)*sb;
        auto *out = static_cast<uint8_t *>(dst) + y*db;
        for (size_t r = 0; r < count; ++r) {
            const auto *p = line + 4*runs[r].start;
            tv116Row(p, p+sb, out, runs[r].count);
            out += 4*runs[r].count;
        }
    }
    return true;
}
