// SPDX-License-Identifier: GPL-2.0-only
#ifndef TV104_WIRE_H
#define TV104_WIRE_H
#include "TV102SampleRFB.h"

enum {
    TV104Frames = 120, TV105FramesLimit = 600, TV104FPS = 15, TV104Width = 628, TV104Height = 1116,
    TV104HeaderBytes = 24, TV104EndBytes = 65, TV104DigestBytes = 32
};
#define TV104Case "TVNC-ENCODE50-001"

static inline void tv104PutBE(uint8_t *output, uint64_t value, size_t length) {
    while (length) {
        output[--length] = (uint8_t)value;
        value >>= 8;
    }
}

static inline void tv104WriteHeader(uint8_t *header, uint32_t length, uint32_t flags) {
    const uint8_t fixed[16] = {0,0,0,1,0,0,0,0,2,116,4,92,0,0,0,50};
    memcpy(header, fixed, sizeof(fixed));
    tv104PutBE(header + 16, length, 4);
    tv104PutBE(header + 20, flags, 4);
}

static inline int tv104ReadHeader(const uint8_t *header, uint32_t *length, uint32_t *flags) {
    uint8_t expected[TV104HeaderBytes];
    tv104WriteHeader(expected, 0, 0);
    if (memcmp(header, expected, 16)) return 0;
    *length = tv101BE32(header + 16);
    *flags = tv101BE32(header + 20);
    return *length > 0 && *length <= TV101_MAX_AU;
}

static inline void tv104EndMessage(uint8_t *message, int request, unsigned frames,
                                   uint64_t bytes, const uint8_t *digest) {
    memset(message, 0, TV104EndBytes);
    message[0] = 248;
    message[4] = request ? 128 : 0;
    message[7] = 1;
    message[8] = 56;
    memcpy(message + 9, "TV13", 4);
    message[13] = 2;
    message[14] = 1;
    tv104PutBE(message + 17, frames, 4);
    tv104PutBE(message + 21, frames, 4);
    tv104PutBE(message + 25, bytes, 8);
    memcpy(message + 33, digest, TV104DigestBytes);
}

static inline int tv104Finish(TV102Socket wire, int server, unsigned frames,
                               uint64_t bytes, const uint8_t *digest, int64_t deadline) {
    if (frames != (wire.live ? TV105FramesLimit : TV104Frames) || !bytes) return 0;
    uint8_t request[TV104EndBytes], reply[TV104EndBytes], received[TV104EndBytes];
    tv104EndMessage(request, 1, frames, bytes, digest);
    tv104EndMessage(reply, 0, frames, bytes, digest);
    if (server && !tv102Write(wire, request, sizeof(request), deadline)) return 0;
    if (!tv102Read(wire, received, sizeof(received), deadline)) return 0;
    if (memcmp(received, server ? reply : request, sizeof(received))) return 0;
    return server || tv102Write(wire, reply, sizeof(reply), deadline);
}
#endif
