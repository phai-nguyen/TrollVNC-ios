// SPDX-License-Identifier: GPL-2.0-only
#pragma once

// Reserve the network prefix in the same allocation. The encoded AU limit
// always applies to the Annex B bytes alone, including any parameter sets.
static NSMutableData *tv130AnnexB(CMSampleBufferRef sample, BOOL requireIDR, BOOL *isIDR,
                                  size_t headroom) {
    if (headroom > 64) return nil;
    CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
    size_t sets = 0;
    int prefixBytes = 0;
    if (!format || CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format, 0, NULL, NULL, &sets, &prefixBytes) != noErr ||
        (prefixBytes != 1 && prefixBytes != 2 && prefixBytes != 4) || sets > 8) return nil;

    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    size_t length = block ? CMBlockBufferGetDataLength(block) : 0;
    if (!length || length > TV101_MAX_AU) return nil;

    size_t span = 0;
    char *source = NULL;
    __attribute__((objc_precise_lifetime)) NSMutableData *raw = nil;
    if (CMBlockBufferGetDataPointer(block, 0, &span, NULL, &source) != noErr ||
        !source || span < length) {
        raw = [NSMutableData dataWithLength:length];
        if (!raw || CMBlockBufferCopyDataBytes(block, 0, length, raw.mutableBytes) != noErr) return nil;
        source = (char *)raw.mutableBytes;
    }
    NSMutableData *annexB = [NSMutableData dataWithCapacity:length + headroom];
    if (!annexB) return nil;
    if (headroom) [annexB setLength:headroom];
    const uint8_t start[] = {0,0,0,1};
    BOOL sps = NO, pps = NO, slice = NO;
    *isIDR = NO;
    if (requireIDR) {
        for (size_t i = 0; i < sets; i++) {
            const uint8_t *bytes = NULL;
            size_t n = 0;
            if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    format, i, &bytes, &n, NULL, NULL) != noErr ||
                !bytes || !n || n > 65536) return nil;
            unsigned type = bytes[0] & 31;
            if (type != 7 && type != 8) return nil;
            sps |= type == 7;
            pps |= type == 8;
            [annexB appendBytes:start length:sizeof(start)];
            [annexB appendBytes:bytes length:n];
        }
    }
    const uint8_t *bytes = (const uint8_t *)source;
    size_t position = 0;
    while (position < length) {
        if ((size_t)prefixBytes > length - position) return nil;
        uint32_t n = 0;
        for (int i = 0; i < prefixBytes; i++) n = (n << 8) | bytes[position++];
        if (!n || n > length - position || (bytes[position] & 128)) return nil;
        unsigned type = bytes[position] & 31;
        if (type == 1 || type == 5 || type == 6 || type == 9) {
            if (annexB.length - headroom + sizeof(start) + n > TV101_MAX_AU) return nil;
            [annexB appendBytes:start length:sizeof(start)];
            [annexB appendBytes:bytes + position length:n];
            slice |= type == 1 || type == 5;
            *isIDR |= type == 5;
        } else if (type != 7 && type != 8 && type != 12) {
            return nil;
        }
        position += n;
    }
    return slice && (!requireIDR || (*isIDR && sps && pps)) ? annexB : nil;
}

static inline NSData *tv104AnnexB(CMSampleBufferRef sample, BOOL requireIDR, BOOL *isIDR) {
    return tv130AnnexB(sample,requireIDR,isIDR,0);
}

