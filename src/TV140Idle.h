// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <sys/socket.h>
#include <errno.h>

// All trial data is owned by clientInput, without a timer or a retained client.
// The output thread only contributes the existing atomic wire139 timestamp.
namespace tv140 {
constexpr uint64_t ms=1000000ULL, start=120*ms, interval=50*ms, oldCap=8000*ms, cap=12000*ms;
constexpr uint64_t duration=240000*ms;
constexpr unsigned budget=1800;
constexpr unsigned char message=217;
struct Read {
    uint64_t wait,ready,type,body;
    static unsigned us(uint64_t a,uint64_t b) {
        if (!a || !b || b<a || (b-a)/1000>=UINT32_MAX) return UINT32_MAX;
        return (unsigned)((b-a)/1000);
    }
};
struct Detail {
    unsigned wait,dispatch,type,body;
    static Detail from(Read r,uint64_t end) {
        return {Read::us(r.wait,r.ready),Read::us(r.ready,r.type),
                Read::us(r.type,r.body),Read::us(r.body,end)};
    }
};
struct Touch {
    uint64_t down,move,idleNs,downNs;
    unsigned trial,arm,sent,count,ago,misses;
    Detail first,second;
    unsigned quality,travel,span;
    uint64_t wireIdleNs,up;
    unsigned rxMoveUs,wasLive;
};
struct Study {
    bool enabled,stopped;
    uint64_t begin,lastContact,ref,next,lastSent;
    unsigned trials,count,sent,misses,errors,qualityTrials;
    uint64_t window;
    unsigned baseSent,renewals,tailSent,attempts;
    Read read;
    Touch row;
    // Activity renews the pulse allowance only. Keep begin and sent monotonic
    // so the Receiver can match cumulative counts over the whole connection.
    bool live(uint64_t now) const {
        return enabled && !stopped && window && now>=window && now-window<duration &&
            sent<UINT32_MAX && sent>=baseSent && sent-baseSent<budget;
    }
    void offer(bool allow,uint64_t now) {
        enabled=allow;
        if (allow && !begin) begin=window=now;
        if (!allow && begin) stopped=true; // no budget reset by renegotiating
    }
    uint64_t since(uint64_t wire) const { return wire>lastContact ? wire : lastContact; }
    void sync(uint64_t wire) {
        const auto recent=since(wire);
        if (ref==recent) return;
        ref=recent; next=ref+start; count=misses=0; lastSent=0;
    }
    // Zero selects the original receive timeout. Wake equally in A and B.
    unsigned timeout(uint64_t now,uint64_t wire,bool held) {
        if (!live(now) || !wire || held) return 0;
        sync(wire);
        if (now<ref || now-ref>=cap) return 0;
        return next<=now ? 1000 : (unsigned)((next-now+999)/1000);
    }
    bool due(uint64_t now,uint64_t wire,bool held) {
        if (!timeout(now,wire,held) || now<next) return false;
        next=now+interval;  // never catch up with bursts
        return true;
    }
    void record(int result,uint64_t now) {
        if (attempts<UINT32_MAX) ++attempts;
        if (result==1) {
            if (ref && now>=ref && now-ref>=oldCap) ++tailSent;
            ++sent; ++count; lastSent=now; next=now+interval;
        } else {
            ++misses;
            if (result<0) { ++errors; stopped=true; }
        }
    }
    void contact(uint64_t now,uint64_t wire,uint64_t serial,bool down,bool moved,bool single,bool up=false) {
        if (down) {
            row={};
            sync(wire);
            if (single && enabled && !stopped && begin && now>=window && serial) {
                // Record eligibility BEFORE renewing. A long pause or a tap
                // with no new frame is still useful input-path evidence.
                if (wire && now>=ref) {
                    row={serial,0,now-ref,now-begin,++trials,1u,sent,count,Read::us(lastSent,now),misses,
                         Detail::from(read,now),{},0,0,0,now-wire,0,UINT32_MAX,(unsigned)live(now)};
                }
                window=now; baseSent=sent; ++renewals;
            }
        }
        if (!single) row={};
        if (moved && row.down && !row.move) {
            row.move=serial;
            row.second=Detail::from(read,now);
            row.rxMoveUs=Read::us(begin+row.downNs,now);
            // Do not renew the V10.41 periodic key-frame experiment.
            if (row.idleNs>=1000*ms && row.idleNs<=7000*ms && live(now) &&
                now>=begin && now-begin<duration && sent<budget)
                row.quality=++qualityTrials;
        }
        if (row.down) row.span=Read::us(begin+row.downNs,now);
        if (row.down && up) row.up=serial;
        lastContact=now;
    }
};

// One complete message per send. No retry, no prefix or partial RFB record.
static inline int writeOne(int fd) {
    const unsigned char b=message;
    int flags=MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
    flags|=MSG_NOSIGNAL;
#endif
    const auto n=send(fd,&b,1,flags);
    if (n==1) return 1;
    if (n<0 && (errno==EINTR || errno==EAGAIN || errno==EWOULDBLOCK || errno==ENOBUFS)) return 0;
    return -1;
}
}
