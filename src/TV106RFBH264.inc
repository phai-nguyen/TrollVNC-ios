// SPDX-License-Identifier: GPL-2.0-only
#import <VideoToolbox/VideoToolbox.h>
#import <CoreVideo/CoreVideo.h>
#include "TV117Rate.h"
#import "../app/TrollVNC/TrollVNC/TV101OpenH264.h"
#import "../app/TrollVNC/TrollVNC/TV104AnnexB.h"

// Accessed by the framebuffer sender under the same send lock that protects the front buffer.
typedef struct {
    VTCompressionSessionRef encoder;
    CVPixelBufferRef pixel;
    int width, height;
    unsigned frames;
    uint64_t lastKeyNs;
    bool limitAccepted;
    int keyCeiling;
    TV117Rate rate;
    uint64_t renderStart, transferStart, wrapStart, unchangedStart;
    uint64_t publishStart, delayedStart, replacedStart, windowEarly;
    uint64_t sourceStart, scaleStart, fastStart, boxStart, windowMaxWrite, windowReturnFrame;
    unsigned encodeStartCount, windowLarge, windowPostponed;
    size_t windowLargestIDR;
    uint64_t captureWorkStart, publishWaitStart, windowDefer, windowSendLock;
    uint64_t deferNs, sendLockNs;
    uint64_t windowCopy, windowVT, windowPack, windowAssemble;
    uint64_t windowRequestMax, windowReturnMax;
    size_t windowLargestAU;
    unsigned windowRequests, windowIDRs;
    uint64_t windowStart, captureStart, windowFrames, windowBytes, windowEncode, windowWrite;
} TV106Encoder;

typedef struct {
    uint64_t totalNs, copyNs, vtNs, packNs;
    BOOL idr, postponed;
} TV106EncodeTiming;

static void tv106ResetEncoder(TV106Encoder *state) {
    if (state->encoder) {
        VTCompressionSessionInvalidate(state->encoder);
        CFRelease(state->encoder);
    }
    if (state->pixel) CVPixelBufferRelease(state->pixel);
    state->encoder = NULL;
    state->pixel = NULL;
    state->width = state->height = 0;
    state->frames = 0;
    state->lastKeyNs = 0;
    state->limitAccepted = false;
    state->keyCeiling = 0;
    state->rate = {};
    state->renderStart = state->transferStart = state->wrapStart = state->unchangedStart = 0;
    state->publishStart = state->delayedStart = state->replacedStart = state->windowEarly = 0;
    state->sourceStart = state->scaleStart = state->fastStart = state->boxStart = 0;
    state->windowMaxWrite = state->windowReturnFrame = 0;
    state->encodeStartCount = state->windowLarge = state->windowPostponed = 0;
    state->windowLargestIDR = 0;
    state->captureWorkStart = state->publishWaitStart = 0;
    state->windowDefer = state->windowSendLock = 0;
    state->windowStart = state->windowFrames = state->windowBytes = 0;
    state->captureStart = state->windowEncode = state->windowWrite = 0;
    state->windowCopy = state->windowVT = state->windowPack = state->windowAssemble = 0;
    state->windowRequestMax = state->windowReturnMax = 0;
    state->windowLargestAU = state->windowRequests = state->windowIDRs = 0;
}

static bool tv106Configure(TV106Encoder *state, int width, int height, int fps, bool limitBursts) {
    tv106ResetEncoder(state);
    // Pad up to the next even pixel for the encoder. RFB keeps the original dimensions.
    int evenWidth = (width + 1) & ~1;
    int evenHeight = (height + 1) & ~1;
    NSDictionary *attrs = @{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}};
    if (CVPixelBufferCreate(kCFAllocatorDefault, evenWidth, evenHeight,
                            kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs,
                            &state->pixel) != kCVReturnSuccess) return false;
    OSStatus code = VTCompressionSessionCreate(kCFAllocatorDefault, evenWidth, evenHeight,
        kCMVideoCodecType_H264, NULL, NULL, NULL, NULL, NULL, &state->encoder);
    // Negotiation may complete after frame one. The force policy below
    // still uses the original interval until a tagged request is active.
    const int keySeconds = tv120KeySeconds(tv114KeySeconds(fps, gH264LowDelay), gH264AdaptiveBitrate);
    state->keyCeiling = keySeconds;
    NSDictionary *settings = @{
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime: @YES,
        (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering: @NO,
        (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel: (__bridge NSString *)kVTProfileLevel_H264_Baseline_AutoLevel,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate: @(fps),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval: @(fps * keySeconds),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration: @(keySeconds),
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate: @(TV117FullRate)
    };
    if (code == noErr) code = VTSessionSetProperties(state->encoder, (__bridge CFDictionaryRef)settings);
    // Optional, in bytes per decode-time interval. Independent of the adaptive mean.
    // A rejected hint must never disable the baseline encoder.
    if (code == noErr && limitBursts) {
        NSArray *limits = @[@125000, @0.25];
        OSStatus result = VTSessionSetProperty(state->encoder, kVTCompressionPropertyKey_DataRateLimits,
                                               (__bridge CFArrayRef)limits);
        state->limitAccepted = result == noErr;
        TVLog(@"V10.22 RFB50 phase=rateLimit bytes=125000 seconds=0.25 status=%d", (int)result);
    }
    if (code == noErr) code = VTCompressionSessionPrepareToEncodeFrames(state->encoder);
    if (code != noErr) {
        // The caller can retry with a fresh unrestricted session if preparation failed.
        if (!state->limitAccepted) tv106ResetEncoder(state);
        return false;
    }
    state->width = width;
    state->height = height;
    state->rate.bps = TV117FullRate;
    return true;
}

static bool tv106CopyPixels(TV106Encoder *state, const char *bgra, int stride) {
    int width = state->width, height = state->height;
    if (!bgra || stride < width * 4 || CVPixelBufferLockBaseAddress(state->pixel, 0) != kCVReturnSuccess)
        return false;
    auto *dst = (uint8_t *)CVPixelBufferGetBaseAddress(state->pixel);
    size_t row = CVPixelBufferGetBytesPerRow(state->pixel);
    size_t content = (size_t)width * 4;
    for (int y = 0; y < height; ++y) {
        memcpy(dst + y * row, bgra + (size_t)y * stride, content);
        if (width & 1) memcpy(dst + y * row + content, dst + y * row + content - 4, 4);
    }
    if (height & 1)
        memcpy(dst + height * row, dst + (height - 1) * row, content + (width & 1 ? 4 : 0));
    CVPixelBufferUnlockBaseAddress(state->pixel, 0);
    return true;
}

static NSData *tv106Encode(TV106Encoder *state, CVPixelBufferRef direct, const char *bgra, int stride, int width, int height,
                           int fps, bool limitBursts, bool refresh, bool adaptive, uint64_t waitNs,
                           BOOL *reset, TV106EncodeTiming *timing) {
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (size_t)width * height > 3000000) return nil;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if ((!state->encoder || state->width != width || state->height != height) &&
        !tv106Configure(state, width, height, fps, limitBursts)) return nil;
    const uint64_t copyStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!direct && !tv106CopyPixels(state, bgra, stride)) return nil;
    timing->copyNs = direct ? 0 : clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - copyStart;

    const int normal = tv114KeySeconds(fps, gH264LowDelay);
    BOOL key = tv120KeyDue(state->rate, start, state->lastKeyNs, normal,
                           adaptive && state->keyCeiling > normal, refresh, waitNs / 1000000ULL);
    timing->postponed = !key && tv114NeedKey(start, state->lastKeyNs, normal, refresh);
    __block NSData *bytes = nil;
    __block BOOL idr = NO;
    __block uint64_t packNs = 0;
    VTEncodeInfoFlags info = 0;
    NSDictionary *force = key ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
    const uint64_t vtStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    OSStatus code = VTCompressionSessionEncodeFrameWithOutputHandler(state->encoder, direct ?: state->pixel,
        CMTimeMake((int64_t)(start / 1000), 1000000), kCMTimeInvalid,
        (__bridge CFDictionaryRef)force, &info,
        ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
            if (status == noErr && sample && !(flags & kVTEncodeInfo_FrameDropped)) {
                const uint64_t packStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                BOOL frameIsIDR = NO;
                bytes = tv104AnnexB(sample, key, &frameIsIDR);
                // An unsolicited IDR must also be independently decodable.
                if (bytes && frameIsIDR && !key) bytes = tv104AnnexB(sample, YES, &frameIsIDR);
                idr = frameIsIDR;
                packNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - packStart;
            }
        });
    if (code == noErr) code = VTCompressionSessionCompleteFrames(state->encoder, kCMTimeInvalid);
    *reset = state->frames == 0;
    const uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    timing->totalNs = end - start;
    timing->vtNs = end - vtStart - packNs;
    timing->packNs = packNs;
    timing->idr = idr;
    if (code != noErr || !bytes.length) return nil;
    if (idr) state->lastKeyNs = start;
    state->frames++;
    return bytes;
}
