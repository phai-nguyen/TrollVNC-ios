// SPDX-License-Identifier: GPL-2.0-only
#import <VideoToolbox/VideoToolbox.h>
#import <CoreVideo/CoreVideo.h>
#import "../app/TrollVNC/TrollVNC/TV101OpenH264.h"
#import "../app/TrollVNC/TrollVNC/TV104AnnexB.h"

// Accessed by the framebuffer sender under the same send lock that protects the front buffer.
typedef struct {
    VTCompressionSessionRef encoder;
    CVPixelBufferRef pixel;
    int width, height;
    unsigned frames;
    uint64_t lastKeyNs;
    uint64_t captureWorkStart, publishWaitStart, windowDefer, windowSendLock;
    uint64_t deferNs, sendLockNs;
    uint64_t windowStart, captureStart, windowFrames, windowBytes, windowEncode, windowWrite;
} TV106Encoder;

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
    state->captureWorkStart = state->publishWaitStart = 0;
    state->windowDefer = state->windowSendLock = 0;
    state->windowStart = state->windowFrames = state->windowBytes = 0;
    state->captureStart = state->windowEncode = state->windowWrite = 0;
}

static bool tv106Configure(TV106Encoder *state, int width, int height, int fps) {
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
    NSDictionary *settings = @{
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime: @YES,
        (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering: @NO,
        (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel: (__bridge NSString *)kVTProfileLevel_H264_Baseline_AutoLevel,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate: @(fps),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval: @(fps * 2),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration: @2,
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate: @3000000
    };
    if (code == noErr) code = VTSessionSetProperties(state->encoder, (__bridge CFDictionaryRef)settings);
    if (code == noErr) code = VTCompressionSessionPrepareToEncodeFrames(state->encoder);
    if (code != noErr) {
        tv106ResetEncoder(state);
        return false;
    }
    state->width = width;
    state->height = height;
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

static NSData *tv106Encode(TV106Encoder *state, const char *bgra, int stride, int width, int height,
                           int fps, BOOL *reset, uint64_t *encodeNanos) {
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (size_t)width * height > 3000000) return nil;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if ((!state->encoder || state->width != width || state->height != height) &&
        !tv106Configure(state, width, height, fps)) return nil;
    if (!tv106CopyPixels(state, bgra, stride)) return nil;

    BOOL key = !state->lastKeyNs || start - state->lastKeyNs >= 2000000000ULL;
    __block NSData *bytes = nil;
    VTEncodeInfoFlags info = 0;
    NSDictionary *force = key ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
    OSStatus code = VTCompressionSessionEncodeFrameWithOutputHandler(state->encoder, state->pixel,
        CMTimeMake((int64_t)(start / 1000), 1000000), kCMTimeInvalid,
        (__bridge CFDictionaryRef)force, &info,
        ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
            if (status == noErr && sample && !(flags & kVTEncodeInfo_FrameDropped)) {
                BOOL idr = NO;
                bytes = tv104AnnexB(sample, key, &idr);
            }
        });
    if (code == noErr) code = VTCompressionSessionCompleteFrames(state->encoder, kCMTimeInvalid);
    *reset = state->frames == 0;
    *encodeNanos = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
    if (code != noErr || !bytes.length) return nil;
    if (key) state->lastKeyNs = start;
    state->frames++;
    return bytes;
}
