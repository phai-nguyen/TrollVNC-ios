// SPDX-License-Identifier: GPL-2.0-only
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#import <VideoToolbox/VTVideoEncoderList.h>
#include "TV123Native.h"
#import <CoreVideo/CoreVideo.h>
#include "TV117Rate.h"
#include "TV141Key.h"
#import "../app/TrollVNC/TrollVNC/TV101OpenH264.h"
#import "../app/TrollVNC/TrollVNC/TV104AnnexB.h"

// Accessed by the framebuffer sender under the same send lock that protects the front buffer.
typedef struct {
    VTCompressionSessionRef encoder;
    CVPixelBufferRef pixel;
    int width, height;
    unsigned frames;
    uint64_t lastKeyNs, lastPTSUs;
    bool appleLL, speedAttempted;
    TV123Times encodeTimes;
    int keyCeiling;
    TV117Rate rate;
    tv141::Gate gate141;
    uint64_t renderStart, transferStart, wrapStart, unchangedStart;
    uint64_t ticksStart, lateStart, wakeStart, txTotal;
    bool txValid;
    uint64_t windowMaxAge, windowMaxPublish, windowMaxQueue;
    unsigned windowBlocked, windowOver, windowOld, windowInline;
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
    uint64_t windowStart, captureStart, windowFrames, windowBytes, windowEncode, windowWrite, windowFull;
} TV106Encoder;

typedef struct {
    uint64_t totalNs, copyNs, vtNs, packNs;
    uint64_t submit135Ns, finish135Ns, afterPack137Ns;
    bool packSeen137;
#if TV142_SHADOW
    uint64_t packEnd142;
#endif
    unsigned drains135;
    BOOL idr, postponed, forcedDrop, inlineOutput;
    unsigned appleDrops;
    tv141::Decision key141;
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
    state->gate141 = {};
    state->lastKeyNs = state->lastPTSUs = 0;
    state->appleLL = state->speedAttempted = false;
    state->ticksStart = state->lateStart = state->wakeStart = 0;
    state->txValid = false;
    state->windowMaxAge = state->windowMaxPublish = state->windowMaxQueue = 0;
    state->windowInline = state->windowBlocked = state->windowOver = state->windowOld = 0;
    state->encodeTimes = {};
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
    state->windowStart = state->windowFrames = state->windowBytes = state->windowFull = 0;
    state->captureStart = state->windowEncode = state->windowWrite = 0;
    state->windowCopy = state->windowVT = state->windowPack = state->windowAssemble = 0;
    state->windowRequestMax = state->windowReturnMax = 0;
    state->windowLargestAU = state->windowRequests = state->windowIDRs = 0;
}

// iOS 15 can omit the hardware flag. Only report a hardware value when
// the actual session ID matches an entry with an explicit boolean.
static void tv123LogEncoder(VTCompressionSessionRef session, bool appleLL) {
    CFTypeRef actual = NULL;
    const OSStatus status = VTSessionCopyProperty(session,kVTCompressionPropertyKey_EncoderID,NULL,&actual);
    CFArrayRef entries = NULL;
    const char *hw = "unknown";
    if (status == noErr && actual && VTCopyVideoEncoderList(NULL,&entries)==noErr && entries) {
        for (NSDictionary *item in (__bridge NSArray *)entries) {
            id name = item[(__bridge NSString *)kVTVideoEncoderList_EncoderID];
            id flag = item[(__bridge NSString *)kVTVideoEncoderList_IsHardwareAccelerated];
            if ([name isEqual:(__bridge id)actual] && flag &&
                CFGetTypeID((__bridge CFTypeRef)flag)==CFBooleanGetTypeID()) {
                hw = CFEqual((__bridge CFTypeRef)flag,kCFBooleanTrue) ? "yes" : "no";
                break;
            }
        }
    }
    TVLog(@"V10.43 RFB50 phase=encoderID appleLL=%d status=%d id=%@ hardware=%s",
          (int)appleLL,(int)status,actual ? (__bridge id)actual : @"unknown",hw);
    if (entries) CFRelease(entries);
    if (actual) CFRelease(actual);
}

static bool tv106Configure(TV106Encoder *state, int width, int height, int fps, unsigned targetBps, bool appleLL, bool fastB) {
    tv106ResetEncoder(state);
    // RFB keeps its original dimensions. A direct surface already has even edges.
    const int evenWidth = (width + 1) & ~1, evenHeight = (height + 1) & ~1;
    NSDictionary *spec = nil;
    if (appleLL) {
        if (@available(iOS 14.5, *)) {
            spec = @{(__bridge NSString *)kVTVideoEncoderSpecification_EnableLowLatencyRateControl:@YES};
        } else {
            return false;
        }
        CFStringRef candidate = NULL;
        const OSStatus probe = VTCopySupportedPropertyDictionaryForEncoder(evenWidth,evenHeight,
            kCMVideoCodecType_H264,(__bridge CFDictionaryRef)spec,&candidate,NULL);
        TVLog(@"V10.43 RFB50 phase=appleProbe size=%dx%d status=%d id=%@",
            evenWidth,evenHeight,(int)probe,candidate ? (__bridge NSString *)candidate : @"unknown");
        if (candidate) CFRelease(candidate);
        // Some systems omit capability information. Creation and IDR decide.
    }
    OSStatus code = VTCompressionSessionCreate(kCFAllocatorDefault, evenWidth, evenHeight,
        kCMVideoCodecType_H264, (__bridge CFDictionaryRef)spec, NULL, NULL, NULL, NULL, &state->encoder);
    const OSStatus createStatus = code;
    // Negotiation may complete after frame one. The force policy below
    // still uses the original interval until a tagged request is active.
    const int keySeconds = tv120KeySeconds(tv114KeySeconds(fps, gH264LowDelay), gH264AdaptiveBitrate);
    state->keyCeiling = keySeconds;
    NSMutableDictionary *settings = [@{
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime: @YES,
        (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering: @NO,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate: @(fps),
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate: @(targetBps)
    } mutableCopy];
    // Apple low-latency rate control selects its own profile/level and GOP.
    // The application still requests a real IDR on reset and periodic refresh.
    if (!appleLL) {
        settings[(__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel] =
            (__bridge NSString *)kVTProfileLevel_H264_Baseline_AutoLevel;
        settings[(__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval] = @(fps * keySeconds);
        settings[(__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration] = @(keySeconds);
    }
    if (code == noErr) code = VTSessionSetProperties(state->encoder, (__bridge CFDictionaryRef)settings);
    const OSStatus settingsStatus = code;
    // Optional hint, applied separately so a rejected property never
    // invalidates the required baseline settings on older device encoders.
    bool hinted = false;
    if (code == noErr && fastB) {
        const auto key = static_cast<const CFStringRef *>(dlsym(RTLD_DEFAULT,
            "kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality"));
        const OSStatus hintStatus = key && *key
            ? VTSessionSetProperty(state->encoder,*key,kCFBooleanTrue)
            : kVTPropertyNotSupportedErr;
        hinted = hintStatus == noErr;
        TVLog(@"V10.43 RFB50 phase=metalSpeed requested=1 accepted=%d status=%d",
              (int)hinted,(int)hintStatus);
    }
    if (code == noErr) code = VTCompressionSessionPrepareToEncodeFrames(state->encoder);
    if (hinted && code != noErr) {
        TVLog(@"V10.43 RFB50 phase=metalSpeed fallback=1 prepare=%d",(int)code);
        return tv106Configure(state,width,height,fps,targetBps,appleLL,false);
    }
    TVLog(@"V10.43 RFB50 phase=encoderCreate requested=%d appleLL=%d size=%dx%d create=%d settingsOrEarlier=%d final=%d",
        gNativeMode,(int)appleLL,evenWidth,evenHeight,(int)createStatus,(int)settingsStatus,(int)code);
    if (code != noErr) {
        tv106ResetEncoder(state);
        return false;
    }
    state->appleLL = appleLL;
    state->width = width;
    state->height = height;
    state->rate.bps = targetBps;
    return true;
}

static bool tv106CopyPixels(TV106Encoder *state, const char *bgra, int stride) {
    int width = state->width, height = state->height;
    if (!bgra || stride < width * 4) return false;
    // Do not reserve another 11 MB surface on the full-scale direct path.
    if (!state->pixel) {
        NSDictionary *attrs = @{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}};
        if (CVPixelBufferCreate(kCFAllocatorDefault,(width+1)&~1,(height+1)&~1,
            kCVPixelFormatType_32BGRA,(__bridge CFDictionaryRef)attrs,&state->pixel)!=kCVReturnSuccess)
            return false;
    }
    if (CVPixelBufferLockBaseAddress(state->pixel,0)!=kCVReturnSuccess) return false;
    auto *dst = (uint8_t *)CVPixelBufferGetBaseAddress(state->pixel);
    size_t row = CVPixelBufferGetBytesPerRow(state->pixel);
    size_t content = (size_t)width * 4;
    if (!dst || row < content + (width & 1 ? 4 : 0)) {
        CVPixelBufferUnlockBaseAddress(state->pixel,0);
        return false;
    }
    for (int y = 0; y < height; ++y) {
        memcpy(dst + y * row, bgra + (size_t)y * stride, content);
        if (width & 1) memcpy(dst + y * row + content, dst + y * row + content - 4, 4);
    }
    if (height & 1)
        memcpy(dst + height * row, dst + (height - 1) * row, content + (width & 1 ? 4 : 0));
    CVPixelBufferUnlockBaseAddress(state->pixel, 0);
    return true;
}

static NSMutableData *tv106Encode(TV106Encoder *state, CVPixelBufferRef direct, const char *bgra, int stride, int width, int height,
                           int fps, unsigned targetBps, bool refresh, bool adaptive, uint64_t waitNs, bool appleLL,
                           BOOL *reset, TV106EncodeTiming *timing, size_t headroom, tv141::Hint hint141 = {}) {
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (size_t)width * height > 3000000) return nil;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const bool fastB = tv132Speed(gNativeMode,direct != NULL,gScale == 1.0,gH264LowDelay,fps);
    const bool recreate = !state->encoder || state->width != width || state->height != height ||
        state->appleLL != appleLL;
    if (tv132Configure(recreate,fastB,state->speedAttempted)) {
        if (!tv106Configure(state,width,height,fps,targetBps,appleLL,fastB)) return nil;
        // Mark the attempt even if VideoToolbox required the unhinted retry.
        state->speedAttempted = fastB;
    }
    const uint64_t copyStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!direct && !tv106CopyPixels(state, bgra, stride)) return nil;
    timing->copyNs = direct ? 0 : clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - copyStart;

    const int normal = tv114KeySeconds(fps, gH264LowDelay);
    const bool due141 = tv120KeyDue(state->rate, start, state->lastKeyNs, normal,
                           adaptive && state->keyCeiling > normal, refresh, waitNs / 1000000ULL);
    timing->key141=state->gate141.plan(start,state->lastKeyNs,refresh,due141,hint141);
    const bool key=timing->key141.force;
    timing->postponed = !key && tv114NeedKey(start, state->lastKeyNs, normal, refresh);
    NSDictionary *force = key ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
    const uint64_t vtStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    NSMutableData *bytes = nil;
    // Finish the first submission before reusing its pixels. No extra RFB
    // credit, copy, key frame or write for an isolated rate-control drop.
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        __block NSMutableData *output = nil;
        __block bool published = false;
        __block bool callbackSeen = false, hadSample = false;
        __block BOOL outputIDR = NO;
        __block uint64_t packNs = 0, packEnd137 = 0;
        __block OSStatus outputStatus = 0;
        __block unsigned outputFlags = 0;
        VTEncodeInfoFlags info = 0;
        state->lastPTSUs = tv124PTS(attempt ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : start, state->lastPTSUs);
        const uint64_t submit135Start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        OSStatus code = VTCompressionSessionEncodeFrameWithOutputHandler(state->encoder, direct ?: state->pixel,
            CMTimeMake((int64_t)state->lastPTSUs, 1000000), kCMTimeInvalid,
            (__bridge CFDictionaryRef)force, &info,
            ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
                callbackSeen = true;
                hadSample = sample != NULL;
                outputStatus = status;
                outputFlags = (unsigned)flags;
                if (status == noErr && sample && !(flags & kVTEncodeInfo_FrameDropped)) {
                    const uint64_t packStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                    BOOL frameIsIDR = NO;
                    output = tv130AnnexB(sample, key, &frameIsIDR, headroom);
                    // An unsolicited IDR must also be independently decodable.
                    if (output && frameIsIDR && !key) output = tv130AnnexB(sample, YES, &frameIsIDR, headroom);
                    outputIDR = frameIsIDR;
                    packEnd137 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                    packNs = packEnd137 - packStart;
                    // Publish only after the sample is fully copied and validated.
                    if (output) __atomic_store_n(&published, true, __ATOMIC_RELEASE);
                }
            });
        // Both direct modes can omit the drain only after the output
        // callback has published a complete, independently owned payload.
        timing->inlineOutput = code == noErr && tv132Inline(appleLL,fastB,direct != NULL,
            __atomic_load_n(&published, __ATOMIC_ACQUIRE));
        // Keep the existing inline decision and drain. Times include any
        // synchronous callback work, not just the codec's hardware service.
        const uint64_t submit135End = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        timing->submit135Ns += submit135End-submit135Start;
        if (code == noErr && !timing->inlineOutput) {
            code = VTCompressionSessionCompleteFrames(state->encoder, kCMTimeInvalid);
            timing->finish135Ns += clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-submit135End;
            ++timing->drains135;
        }
        *reset = state->frames == 0;
        const uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        timing->totalNs = end - start;
        timing->vtNs = end - vtStart - packNs;
        timing->packNs = packNs;
        if (tv129Retry(appleLL, key, force != nil, code == noErr, callbackSeen, outputStatus == noErr,
                          (outputFlags & kVTEncodeInfo_FrameDropped) != 0, hadSample)) {
            ++timing->appleDrops;
            timing->forcedDrop = key;
            if (attempt == 0) continue;
            return nil;
        }
        if (code != noErr || output.length <= headroom || (key && !outputIDR)) {
            TVLog(@"V10.43 RFB50 phase=encoderError appleLL=%d status=%d output=%d flags=%u key=%d idr=%d",
                  (int)appleLL,(int)code,(int)outputStatus,outputFlags,(int)key,(int)outputIDR);
            return nil;
        }
        bytes = output;
        // Read only after the existing inline acquire or successful drain.
        // The tail includes callback return and any delay resuming this writer.
        timing->packSeen137 = packEnd137 && packEnd137 <= end;
        timing->afterPack137Ns = timing->packSeen137 ? end-packEnd137 : 0;
#if TV142_SHADOW
        timing->packEnd142 = timing->packSeen137 ? packEnd137 : 0;
#endif
        timing->idr = outputIDR;
        break;
    }
    if (*reset) {
        tv123LogEncoder(state->encoder,appleLL);
        // tv104AnnexB already verified SPS, PPS and an actual IDR.
        size_t offset=0, n=0;
        const uint8_t *nal=NULL;
        while (tv101ReadNAL((const uint8_t *)bytes.bytes+headroom,bytes.length-headroom,&offset,&nal,&n)==1) {
            if ((nal[0]&31)==7 && n>=4) {
                TVLog(@"V10.43 RFB50 phase=firstIDR appleLL=%d direct=%d profileIDC=%u constraints=%u levelIDC=%u",
                    (int)appleLL,(int)(direct!=NULL),(unsigned)nal[1],(unsigned)nal[2],(unsigned)nal[3]);
                break;
            }
        }
    }
    state->gate141.finish(timing->idr);
    if (timing->idr) state->lastKeyNs = start;
    state->frames++;
    return bytes;
}
