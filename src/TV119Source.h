// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Token = (manual run number << 1) | active. An inactive token keeps its
// number, so even a complete on/off pair between reports is observable.
typedef enum { TVUnmarked, TVRemote, TVDirect, TVMixed, TVTransition } TVOrigin;
static inline TVOrigin tvSourceOf(uint32_t before, uint32_t after, bool remote) {
    if (before != after) return remote ? TVMixed : TVTransition;
    if (after & 1u) return remote ? TVMixed : TVDirect;
    return remote ? TVRemote : TVUnmarked;
}
static inline const char *tvSourceName(TVOrigin source) {
    switch (source) {
        case TVDirect: return "A11_DIRECT";
        case TVRemote: return "A14_REMOTE";
        case TVMixed: return "MIXED";
        case TVTransition: return "TRANSITION";
        default: return "UNMARKED";
    }
}
static inline const char *tvSourceTitle(TVOrigin source) {
    switch (source) {
        case TVDirect: return "A11 trực tiếp (đánh dấu)";
        case TVRemote: return "A14 điều khiển";
        case TVMixed: return "Xen kẽ hai nguồn";
        case TVTransition: return "Đổi lượt đo";
        default: return "Chưa xác định nguồn";
    }
}
