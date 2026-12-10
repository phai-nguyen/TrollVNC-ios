// SPDX-License-Identifier: GPL-2.0-only
// Bounded OFFLINE fixture reader. Never registered with a socket/RFB client.
// Deliberate subset: one full-screen rectangle per FramebufferUpdate.
#ifndef TV101_OPEN_H264_H
#define TV101_OPEN_H264_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define TV101_MAX_BYTES (16U * 1024U * 1024U)
#define TV101_MAX_AU (2U * 1024U * 1024U)
typedef struct { const uint8_t *data; size_t length; uint32_t flags; } TV101Rect;
static inline uint32_t tv101BE32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
// Returns 1 = rectangle, 0 = EOF, -1 = malformed/outside fixture subset.
static inline int tv101ReadUpdate(const uint8_t *p, size_t n, size_t *offset, TV101Rect *r) {
    if (!p || !offset || !r || n>TV101_MAX_BYTES || *offset>n) return -1;
    if (*offset==n) return 0;
    size_t at=*offset;
    if (n-at<24) return -1;
    const uint8_t *h=p+at;
    if (h[0]!=0 || h[1]!=0 || h[2]!=0 || h[3]!=1 ||
        h[4]!=0 || h[5]!=0 || h[6]!=0 || h[7]!=0 ||
        h[8]!=2 || h[9]!=116 || h[10]!=4 || h[11]!=92 || tv101BE32(h+12)!=50) return -1;
    uint32_t bytes=tv101BE32(h+16);
    if (bytes>TV101_MAX_AU || bytes>n-at-24) return -1;
    r->flags=tv101BE32(h+20); r->data=h+24; r->length=bytes;
    *offset=at+24+bytes; return 1;
}
static inline size_t tv101StartCode(const uint8_t *p, size_t n, size_t i) {
    if (i>n || n-i<3 || p[i] || p[i+1]) return 0;
    if (p[i+2]==1) return 3;
    return n-i>=4 && !p[i+2] && p[i+3]==1 ? 4 : 0;
}
// Annex B -> NAL spans. Supports 3/4-byte prefixes, excludes trailing_zero_8bits.
static inline int tv101ReadNAL(const uint8_t *p, size_t n, size_t *offset,
                               const uint8_t **nal, size_t *bytes) {
    if (!p || !offset || !nal || !bytes || n>TV101_MAX_AU || *offset>n) return -1;
    if (*offset==n) return 0;
    size_t prefix=tv101StartCode(p,n,*offset);
    if (!prefix) return -1;
    size_t start=*offset+prefix, end=start;
    while (end<n && !tv101StartCode(p,n,end)) end++;
    *offset=end;
    while (end>start && p[end-1]==0) end--;
    if (end==start || (p[start]&0x80) || !(p[start]&31)) return -1;
    *nal=p+start; *bytes=end-start; return 1;
}
#endif
