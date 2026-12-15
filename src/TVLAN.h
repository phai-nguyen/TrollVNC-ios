// SPDX-License-Identifier: GPL-2.0-or-later
// TVL1, shared by both apps. One password-authenticated RFB connection
// dedicated to a single test. Neither endpoint requests a framebuffer.
#pragma once
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

enum {
    TVLANBlock = 32768, TVLANMaxBlocks = 8192, TVLANPings = 9,
    TVLANSendUs = 5500000, TVLANWarmUs = 500000, TVLANIdleUs = 2500000,
    TVLANLimitUs = 22000000
};

typedef struct {
    uint32_t bytes, elapsedUs, maxGapUs, lowKbps, windows;
} TVLANRate;
typedef struct {
    uint32_t run, medianUs;
    TVLANRate down, up; // down is server -> receiver
} TVLANResult;
typedef struct {
    int fd;
    void *context;
    bool (*cancelled)(void *);
    void (*progress)(void *, unsigned phase, const TVLANResult *);
    uint64_t deadline;
    bool confirmed;
} TVLANLink;

static inline double tvLANMbps(TVLANRate r) {
    return r.elapsedUs ? (8.0 * r.bytes) / r.elapsedUs : 0;
}
static inline uint64_t tvLANNow(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
}

// Accept IPv4 and IPv4-mapped endpoints on the same Wi-Fi subnet.
// A DNS name, cellular address, routed remote host or loopback is not a LAN test.
static inline bool tvLANAddress(const struct sockaddr *sa, struct in_addr *out) {
    if (sa->sa_family == AF_INET) {
        *out = ((const struct sockaddr_in *)sa)->sin_addr;
        return true;
    }
    if (sa->sa_family != AF_INET6) return false;
    const struct in6_addr *v6 = &((const struct sockaddr_in6 *)sa)->sin6_addr;
    if (!IN6_IS_ADDR_V4MAPPED(v6)) return false;
    memcpy(out, &v6->s6_addr[12], sizeof(*out));
    return true;
}
static inline bool tvLANSubnet(uint32_t local, uint32_t peer, uint32_t mask) {
    // Inputs are host order. Refuse self, multicast, network and broadcast.
    return mask && local != peer && (local & mask) == (peer & mask) &&
        (peer >> 24) != 127 && (peer >> 24) != 0 && (peer >> 24) < 224 &&
        (peer & ~mask) && (peer & ~mask) != ~mask;
}
static inline bool tvLANInterface(const char *name) {
    // The iPhone hosting Personal Hotspot may use a local bridge.
    return name && (!strcmp(name,"en0") || !strcmp(name,"bridge100") ||
                    !strcmp(name,"bridge0") || !strcmp(name,"ap1"));
}
static inline bool tvLANWiFi(struct in_addr peer, const struct in_addr *local) {
    struct ifaddrs *all = NULL;
    if (getifaddrs(&all) != 0) return false;
    bool ok = false;
    for (const struct ifaddrs *it = all; it && !ok; it = it->ifa_next) {
        if (!it->ifa_addr || !it->ifa_netmask || it->ifa_addr->sa_family != AF_INET ||
            !tvLANInterface(it->ifa_name)) continue;
        struct in_addr ip = ((const struct sockaddr_in *)it->ifa_addr)->sin_addr;
        struct in_addr mask = ((const struct sockaddr_in *)it->ifa_netmask)->sin_addr;
        ok = (!local || local->s_addr == ip.s_addr) &&
            tvLANSubnet(ntohl(ip.s_addr), ntohl(peer.s_addr), ntohl(mask.s_addr));
    }
    freeifaddrs(all);
    return ok;
}
static inline bool tvLANSocketOnWiFi(int fd) {
    struct sockaddr_storage a, b;
    socklen_t na = sizeof(a), nb = sizeof(b);
    struct in_addr local, peer;
    return !getsockname(fd, (struct sockaddr *)&a, &na) &&
        !getpeername(fd, (struct sockaddr *)&b, &nb) &&
        tvLANAddress((struct sockaddr *)&a, &local) &&
        tvLANAddress((struct sockaddr *)&b, &peer) && tvLANWiFi(peer, &local);
}

static inline bool tvLANWaitIO(TVLANLink *link, bool writing, void *bytes, size_t left, uint64_t idleUs) {
    uint8_t *p = (uint8_t *)bytes;
    uint64_t idle = tvLANNow() + idleUs;
    while (left) {
        const uint64_t now = tvLANNow();
        if (link->cancelled && link->cancelled(link->context)) { errno = ECANCELED; return false; }
        if (now >= idle || now >= link->deadline) { errno = ETIMEDOUT; return false; }
        int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
        if (writing) flags |= MSG_NOSIGNAL;
#endif
        ssize_t n = writing ? send(link->fd, p, left, flags) : recv(link->fd, p, left, flags);
        if (n > 0) {
            p += n;
            left -= (size_t)n;
            idle = now + idleUs;
            continue;
        }
        if (!n) { errno = ECONNRESET; return false; }
        if (errno == EINTR) continue;
        if (errno != EWOULDBLOCK && errno != EAGAIN) return false;
        struct pollfd wait = {link->fd, (short)(writing ? POLLOUT : POLLIN), 0};
        if (poll(&wait, 1, 75) < 0 && errno != EINTR) return false;
    }
    return true;
}
static inline bool tvLANIO(TVLANLink *link, bool writing, void *bytes, size_t left) {
    return tvLANWaitIO(link, writing, bytes, left, TVLANIdleUs);
}
static inline bool tvLANWord(TVLANLink *link, bool writing, uint32_t expected) {
    uint32_t word = htonl(expected);
    if (!tvLANIO(link, writing, &word, sizeof(word))) return false;
    if (ntohl(word) != expected) { errno = EPROTO; return false; }
    return true;
}
static inline bool tvLANPing(TVLANLink *link, bool server, uint32_t *median) {
    uint32_t samples[TVLANPings];
    for (unsigned i = 0; i < TVLANPings; ++i) {
        const uint64_t before = tvLANNow();
        if (!tvLANWord(link, !server, 0x504e4700u + i) ||
            !tvLANWord(link, server, 0x504e4700u + i)) return false;
        uint32_t us = (uint32_t)(tvLANNow() - before);
        unsigned j = i;
        while (j && samples[j - 1] > us) { samples[j] = samples[j - 1]; --j; }
        samples[j] = us;
    }
    uint32_t wire = htonl(samples[TVLANPings / 2]);
    if (!tvLANIO(link, !server, &wire, sizeof(wire))) return false;
    *median = ntohl(wire);
    if (*median > TVLANLimitUs) { errno = EPROTO; return false; }
    return true;
}

typedef struct {
    uint64_t started, previous, windowAt;
    uint32_t warmBlocks, windowBytes;
} TVLANMeter;

static inline void tvLANCloseWindow(TVLANMeter *m, TVLANRate *r) {
    uint32_t kbps = (uint32_t)(8ULL * m->windowBytes / 1000);
    if (!r->windows || kbps < r->lowKbps) r->lowKbps = kbps;
    ++r->windows;
    m->windowAt += 1000000;
    m->windowBytes = 0;
}

// Time only bytes delivered to the receiving application. Drop the warm-up
// (0.5 s or 8 MiB). A stalled interval counts even when no data arrived.
static inline void tvLANRecord(TVLANMeter *m, TVLANRate *r, uint32_t block, uint64_t now) {
    if (!m->started) {
        if (now - m->previous < TVLANWarmUs && block < 256) return;
        m->started = m->previous = m->windowAt = now;
        m->warmBlocks = block;
        return;
    }
    uint32_t gap = (uint32_t)(now - m->previous);
    if (gap > r->maxGapUs) r->maxGapUs = gap;
    m->previous = now;
    r->elapsedUs = (uint32_t)(now - m->started);
    r->bytes = (block - m->warmBlocks) * TVLANBlock;
    // Credit a completed block to (t, t + 1s]. Account for empty seconds
    // during a stall instead of averaging the stall into a longer bucket.
    while (now - m->windowAt > 1000000) {
        tvLANCloseWindow(m, r);
    }
    m->windowBytes += TVLANBlock;
    if (now - m->windowAt == 1000000) {
        tvLANCloseWindow(m, r);
    }
}

static inline bool tvLANStream(TVLANLink *link, bool sending, TVLANRate *rate, uint8_t *buf) {
    uint64_t start = tvLANNow();
    TVLANMeter meter = {0, start, 0, 0, 0};
    uint32_t count = 0;
    for (;;) {
        if (sending) {
            if (count >= TVLANMaxBlocks || tvLANNow() - start >= TVLANSendUs) {
                if (!tvLANWord(link, true, 0)) return false;
                break;
            }
            uint32_t seq = htonl(++count);
            memcpy(buf, &seq, sizeof(seq));
            if (!tvLANIO(link, true, buf, TVLANBlock + 4)) return false;
        } else {
            uint32_t seq;
            if (!tvLANIO(link, false, &seq, sizeof(seq))) return false;
            if (!seq) break;
            if (++count > TVLANMaxBlocks || ntohl(seq) != count) { errno = EPROTO; return false; }
            if (!tvLANIO(link, false, buf + 4, TVLANBlock)) return false;
            tvLANRecord(&meter, rate, count, tvLANNow());
        }
    }
    uint32_t fields[] = {htonl(rate->bytes), htonl(rate->elapsedUs), htonl(rate->maxGapUs),
                         htonl(rate->lowKbps), htonl(rate->windows)};
    // A successful send() may still leave data in TCP. Allow the final
    // blocks to drain before waiting for the remote byte/time report.
    if (!tvLANWaitIO(link, !sending, fields, sizeof(fields), sending ? 6000000 : TVLANIdleUs)) return false;
    rate->bytes = ntohl(fields[0]);
    rate->elapsedUs = ntohl(fields[1]);
    rate->maxGapUs = ntohl(fields[2]);
    rate->lowKbps = ntohl(fields[3]);
    rate->windows = ntohl(fields[4]);
    if (!rate->bytes || rate->bytes > count * TVLANBlock || rate->bytes % TVLANBlock ||
        !rate->elapsedUs || rate->elapsedUs > TVLANLimitUs || rate->maxGapUs > rate->elapsedUs ||
        rate->windows > rate->elapsedUs / 1000000) { errno = EPROTO; return false; }
    return true;
}

// The server's authenticated RFB parser has already consumed SetEncodings.
// Older servers see only a standard encoding offer. No probe bytes follow
// until the exact TVL1 acknowledgement has been received.
static inline bool tvLANRun(TVLANLink *link, bool server, TVLANResult *out) {
    memset(out, 0, sizeof(*out));
    link->confirmed = false;
    link->deadline = tvLANNow() + TVLANLimitUs;
    int one = 1;
#ifdef SO_NOSIGPIPE
    if (setsockopt(link->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one))) return false;
#endif
    (void)setsockopt(link->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    // Only this short-lived socket is tuned. Bound kernel queueing on slow
    // links, without increasing a smaller send buffer or changing live RFB.
    int current = 0;
    const int cap = 256 * 1024;
    socklen_t len = sizeof(current);
    if (!getsockopt(link->fd, SOL_SOCKET, SO_SNDBUF, &current, &len) && current > cap)
        (void)setsockopt(link->fd, SOL_SOCKET, SO_SNDBUF, &cap, sizeof(cap));
    uint8_t offer[] = {2, 0, 0, 1, 0xd4, 'L', 'N', '1'};
    if (!server && !tvLANIO(link, true, offer, sizeof(offer))) return false;
    if (!tvLANWord(link, server, 0x54564c31u)) return false;
    link->confirmed = true;
    uint32_t run = htonl((uint32_t)tvLANNow());
    if (!tvLANIO(link, !server, &run, sizeof(run))) return false;
    out->run = ntohl(run); // Non-secret, just correlate the two logs.
    if (!tvLANPing(link, server, &out->medianUs)) return false;
    uint8_t *buf = (uint8_t *)malloc(TVLANBlock + 4);
    if (!buf) return false;
    bool ok = true;
    for (unsigned phase = 1; phase <= 2 && ok; ++phase) {
        if (link->progress) link->progress(link->context, phase, out);
        bool sending = (phase == 1) == server;
        // Never echo incoming data, clipboard contents, screen or passwords.
        if (sending) {
            uint32_t x = 0x7c01b50du;
            for (unsigned i = 4; i < TVLANBlock + 4; ++i) {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                buf[i] = (uint8_t)x;
            }
        }
        ok = tvLANStream(link, sending, phase == 1 ? &out->down : &out->up, buf);
    }
    free(buf);
    return ok && tvLANWord(link, !server, 0x444f4e45u) && tvLANWord(link, server, 0x444f4e45u);
}
