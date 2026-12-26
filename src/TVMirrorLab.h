// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
namespace TVMirrorLab {
enum Result { Invalid, Copied, Verified, Repaired };
inline bool eligible(bool full,size_t w,size_t h,size_t bytes) {
    return full && w==2208 && h==1242 && bytes>=w*h*4;
}
// Both views must have h rows and independent storage. Skip source padding.
inline Result copyOrCheck(uint8_t *dst,const uint8_t *src,size_t pitch,size_t w,size_t h,bool check) {
    if (!dst || !src || !w || !h || w>SIZE_MAX/4 || pitch<w*4 || pitch>SIZE_MAX/h)
        return Invalid;
    const size_t row=w*4;
    if (check) {
        size_t y=0;
        while (y<h && !memcmp(dst+y*row,src+y*pitch,row)) ++y;
        if (y==h) return Verified;
    }
    for (size_t y=0;y<h;++y) memcpy(dst+y*row,src+y*pitch,row);
    return check ? Repaired : Copied;
}
}
