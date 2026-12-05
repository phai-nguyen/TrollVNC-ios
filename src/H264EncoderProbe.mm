// SPDX-License-Identifier: GPL-2.0-only
#import "H264EncoderProbe.h"
#import "Logging.h"
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#import <VideoToolbox/VTVideoEncoderList.h>
#import <Foundation/Foundation.h>
#include <atomic>
#include <cstring>
#include <time.h>

namespace {
constexpr int kMaxFrames = 120;
constexpr double kMaxSeconds = 20.0;
constexpr int kFPS = 30;
constexpr int kBitrate = 3000000;
std::atomic_bool busy{false}, done{false};
std::atomic<unsigned> skipped{0};
dispatch_queue_t worker;
dispatch_once_t queueOnce;
// Capture-path fields (main thread only).
double captureStart = 0, lastCapture = 0;
// Worker-only session state. Output callback uses atomic result fields.
VTCompressionSessionRef encoder = nullptr;
int encW = 0, encH = 0, submitted = 0, outputCount = 0, keyframes = 0;
size_t totalBytes = 0;
double start = 0, totalMs = 0, maxMs = 0;
bool allHardwareConfirmed = true;
// Selected explicitly from the iOS encoder list; never assume hardware from codec alone.
NSString *selectedHardwareID = nil;
std::atomic<int> cbStatus{0};
std::atomic<size_t> cbBytes{0};
std::atomic_bool cbKey{false}, cbReceived{false};
std::atomic<uint64_t> cbEndNs{0};

uint64_t ticks() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
double seconds() { return ticks() / 1e9; }
void releaseEncoder() {
    if (!encoder) return;
    VTCompressionSessionInvalidate(encoder);
    CFRelease(encoder);
    encoder = nullptr;
}
void finish(NSString *reason) {
    if (done.exchange(true)) return;
    releaseEncoder();
    double elapsed = start ? seconds() - start : 0;
    TVLog(@"V8.1 H264 SUMMARY reason=%@ submitted=%d encoded=%d skippedBusy=%u keyframes=%d bytes=%zu elapsed=%.3fs fps=%.2f bitrateKbps=%.1f avgEncodeMs=%.2f maxEncodeMs=%.2f hardwareConfirmed=%d",
          reason, submitted, outputCount, skipped.load(), keyframes, totalBytes, elapsed,
          elapsed > 0 ? outputCount / elapsed : 0, elapsed > 0 ? totalBytes * 8.0 / elapsed / 1000.0 : 0,
          outputCount ? totalMs / outputCount : 0, maxMs, (int)(outputCount > 0 && allHardwareConfirmed));
}
void output(void *, void *, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
    cbStatus.store((int)status);
    cbEndNs.store(ticks());
    if (status != noErr || (flags & kVTEncodeInfo_FrameDropped) || !sample ||
        !CMSampleBufferDataIsReady(sample)) return;
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    if (!block) return;
    cbBytes.store(CMBlockBufferGetDataLength(block));
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    bool key = true;
    if (attachments && CFArrayGetCount(attachments) > 0) {
        CFDictionaryRef dict = (CFDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
        key = !CFDictionaryContainsKey(dict, kCMSampleAttachmentKey_NotSync);
    }
    cbKey.store(key);
    cbReceived.store(true);
}
bool setProperty(CFStringRef key, CFTypeRef val) {
    OSStatus st = VTSessionSetProperty(encoder, key, val);
    TVLog(@"V8.1 H264 property %@ status=%d", (__bridge NSString *)key, (int)st);
    return st == noErr;
}
NSString *selectHardwareH264() {
    CFArrayRef entries = nullptr;
    OSStatus st = VTCopyVideoEncoderList(nullptr, &entries);
    TVLog(@"V8.1 H264 encoder-list status=%d count=%ld", (int)st,
          entries ? (long)CFArrayGetCount(entries) : 0L);
    if (st != noErr || !entries) {
        if (entries) CFRelease(entries);
        return nil;
    }
    NSString *selected = nil;
    for (NSDictionary *entry in (__bridge NSArray *)entries) {
        NSNumber *codec = entry[(__bridge NSString *)kVTVideoEncoderList_CodecType];
        if (![codec isKindOfClass:NSNumber.class] || codec.unsignedIntValue != kCMVideoCodecType_H264) continue;
        NSString *encoderID = entry[(__bridge NSString *)kVTVideoEncoderList_EncoderID];
        id hardware = entry[(__bridge NSString *)kVTVideoEncoderList_IsHardwareAccelerated];
        BOOL confirmed = hardware && CFGetTypeID((__bridge CFTypeRef)hardware) == CFBooleanGetTypeID()
            && CFEqual((__bridge CFTypeRef)hardware, kCFBooleanTrue);
        TVLog(@"V8.1 H264 candidate encoderID=%@ hardwareFlag=%@ confirmed=%d",
              encoderID ?: @"unavailable", hardware ?: @"missing", confirmed);
        if (!selected && confirmed && [encoderID isKindOfClass:NSString.class] && encoderID.length)
            selected = [encoderID copy];
    }
    CFRelease(entries);
    return selected;
}
bool setup(int w, int h) {
    if (encoder && w == encW && h == encH) return true;
    releaseEncoder();
    selectedHardwareID = selectHardwareH264();
    if (!selectedHardwareID) {
        TVLog(@"V8.1 H264 no explicitly hardware-flagged H264 encoder; no software fallback");
        return false;
    }
    NSDictionary *spec = @{(__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: selectedHardwareID};
    NSDictionary *attrs = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferWidthKey: @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(h),
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, kCMVideoCodecType_H264,
        (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)attrs, nullptr, output, nullptr, &encoder);
    TVLog(@"V8.1 H264 create status=%d size=%dx%d input=BGRA selectedHardwareID=%@", (int)st, w, h, selectedHardwareID);
    if (st != noErr || !encoder) return false;
    encW = w; encH = h;
    bool essential = setProperty(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    essential &= setProperty(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    essential &= setProperty(kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_Baseline_AutoLevel);
    essential &= setProperty(kVTCompressionPropertyKey_AverageBitRate, (__bridge CFNumberRef)@(kBitrate));
    setProperty(kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFNumberRef)@(kFPS));
    setProperty(kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFNumberRef)@(kFPS));
    setProperty(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, (__bridge CFNumberRef)@1);
    if (!essential) return false;
    st = VTCompressionSessionPrepareToEncodeFrames(encoder);
    TVLog(@"V8.1 H264 prepare status=%d", (int)st);
    return st == noErr;
}
void checkHardware() {
    CFTypeRef encoderID = nullptr;
    OSStatus st = VTSessionCopyProperty(encoder, kVTCompressionPropertyKey_EncoderID,
                                        kCFAllocatorDefault, &encoderID);
    bool hw = st == noErr && encoderID && selectedHardwareID &&
              CFGetTypeID(encoderID) == CFStringGetTypeID() &&
              CFEqual(encoderID, (__bridge CFStringRef)selectedHardwareID);
    TVLog(@"V8.1 H264 hardware queryStatus=%d hardware=%d selectedID=%@ encoderID=%@",
          (int)st, (int)hw, selectedHardwareID, encoderID ? (__bridge id)encoderID : @"unavailable");
    if (encoderID) CFRelease(encoderID);
    allHardwareConfirmed &= hw;
}
} // namespace

void TVH264ProbeSubmit(const uint8_t *bgra, int w, int h, size_t stride) {
    if (done.load() || !bgra || w <= 0 || h <= 0 || w > 1920 || h > 1920 ||
        (w & 1) || (h & 1) || stride < (size_t)w * 4) return;
    const double now = seconds();
    if (lastCapture && now - lastCapture < 1.0 / kFPS) return;
    if (busy.exchange(true)) { skipped.fetch_add(1); return; }
    if (done.load()) { busy.store(false); return; }
    lastCapture = now;
    dispatch_once(&queueOnce, ^{
        worker = dispatch_queue_create("vn.phai.trollvnc.h264probe", DISPATCH_QUEUE_SERIAL);
    });
    if (!captureStart) {
        captureStart = now;
        dispatch_async(worker, ^{ start = seconds(); TVLog(@"V8.1 H264 BEGIN maxFrames=%d maxSeconds=%.0f fpsTarget=%d bitrate=%d noTransport=1", kMaxFrames, kMaxSeconds, kFPS, kBitrate); });
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kMaxSeconds * NSEC_PER_SEC)), worker, ^{ finish(@"time-limit"); });
    }
    // Private IOSurface-backed buffer; original RFB back buffer is reused.
    // Only one frame can be queued. Avoid sharing mutable capture storage.
    CVPixelBufferRef pb = nullptr;
    NSDictionary *attrs = @{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}};
    CVReturn cr = CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_32BGRA,
                                      (__bridge CFDictionaryRef)attrs, &pb);
    if (cr != kCVReturnSuccess || !pb) {
        if (pb) CFRelease(pb);
        dispatch_async(worker, ^{ TVLog(@"V8.1 H264 pixel allocation failed=%d", (int)cr); finish(@"pixel-allocation"); busy.store(false); });
        return;
    }
    cr = CVPixelBufferLockBaseAddress(pb, 0);
    if (cr != kCVReturnSuccess) {
        CFRelease(pb);
        dispatch_async(worker, ^{ TVLog(@"V8.1 H264 pixel lock failed=%d", (int)cr); finish(@"pixel-lock"); busy.store(false); });
        return;
    }
    uint8_t *dst = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
    size_t dstStride = CVPixelBufferGetBytesPerRow(pb);
    if (!dst || dstStride < (size_t)w * 4) {
        CVPixelBufferUnlockBaseAddress(pb, 0); CFRelease(pb);
        dispatch_async(worker, ^{ finish(@"invalid-pixel-buffer"); busy.store(false); });
        return;
    }
    for (int y=0; y<h; ++y) memcpy(dst + y*dstStride, bgra + y*stride, (size_t)w*4);
    CVPixelBufferUnlockBaseAddress(pb, 0);
    dispatch_async(worker, ^{
        @autoreleasepool {
            if (!done.load()) {
                bool newSession = !encoder || encW != w || encH != h;
                if (!setup(w,h)) finish(@"encoder-setup-failed");
                else {
                    cbStatus.store(0); cbBytes.store(0); cbReceived.store(false); cbKey.store(false); cbEndNs.store(0);
                    uint64_t begin = ticks();
                    ++submitted;
                    CMTime pts = CMTimeMakeWithSeconds(now - captureStart, 1000000);
                    VTEncodeInfoFlags flags = 0;
                    OSStatus st = VTCompressionSessionEncodeFrame(encoder, pb, pts, CMTimeMake(1,kFPS),
                                                                  nullptr, nullptr, &flags);
                    // Probe-only drain: guarantees one in-flight frame and bounds memory.
                    OSStatus drain = st == noErr ? VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid) : st;
                    if (st != noErr || drain != noErr || cbStatus.load() != noErr) {
                        TVLog(@"V8.1 H264 encode failure submit=%d drain=%d callback=%d", (int)st, (int)drain, cbStatus.load());
                        finish(@"encode-failed");
                    } else if (cbReceived.load() && cbBytes.load() > 0) {
                        ++outputCount;
                        totalBytes += cbBytes.load();
                        if (cbKey.load()) ++keyframes;
                        uint64_t end = cbEndNs.load();
                        double ms = end >= begin ? (end-begin)/1e6 : 0;
                        totalMs += ms; if (ms > maxMs) maxMs = ms;
                        if (newSession || outputCount == 1) checkHardware();
                        if (outputCount == 1 || outputCount % 30 == 0)
                            TVLog(@"V8.1 H264 frame=%d bytes=%zu key=%d encodeMs=%.2f", outputCount, cbBytes.load(), (int)cbKey.load(), ms);
                    } else {
                        TVLog(@"V8.1 H264 no encoded output submitted=%d flags=%u", submitted, (unsigned)flags);
                    }
                    if (submitted >= kMaxFrames) finish(@"frame-limit");
                }
            }
            CFRelease(pb);
            busy.store(false);
        }
    });
}
