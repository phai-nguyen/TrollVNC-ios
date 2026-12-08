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
#include <sys/resource.h>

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
NSString *selectedEncoderID = nil;
bool selectedFlagTrue = false, sessionChecked = false, allIDsMatch = true;
bool anySPS = false, anyPPS = false;
double cpuStart = -1;
std::atomic_bool cbSPS{false}, cbPPS{false};
std::atomic<int> cbFormatStatus{-1}, cbNALHeaderLength{0};
std::atomic<int> cbStatus{0};
std::atomic<size_t> cbBytes{0};
std::atomic_bool cbKey{false}, cbReceived{false};
std::atomic<uint64_t> cbEndNs{0};

uint64_t ticks() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
double seconds() { return ticks() / 1e9; }
double cpuSeconds() {
    struct rusage u = {};
    if (getrusage(RUSAGE_SELF, &u) != 0) return -1;
    return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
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
    double cpuEnd = cpuSeconds();
    double cpuPct = elapsed > 0 && cpuStart >= 0 && cpuEnd >= cpuStart ? 100.0*(cpuEnd-cpuStart)/elapsed : -1;
    bool confirmed = outputCount > 0 && allHardwareConfirmed;
    TVLog(@"V8.2 H264 SUMMARY reason=%@ submitted=%d encoded=%d skippedBusy=%u keyframes=%d bytes=%zu elapsed=%.3fs fps=%.2f bitrateKbps=%.1f avgEncodeMs=%.2f maxEncodeMs=%.2f hardwareConfirmed=%d hardware=%@ sessionIDsMatch=%d sps=%d pps=%d processCPUPercent=%.1f",
          reason, submitted, outputCount, skipped.load(), keyframes, totalBytes, elapsed,
          elapsed > 0 ? outputCount / elapsed : 0, elapsed > 0 ? totalBytes * 8.0 / elapsed / 1000.0 : 0,
          outputCount ? totalMs / outputCount : 0, maxMs, (int)confirmed, confirmed ? @"confirmed" : @"unknown", (int)(outputCount > 0 && allIDsMatch), (int)anySPS, (int)anyPPS, cpuPct);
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
    // Format metadata only: never save or transmit compressed payload.
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
    if (fmt && CMFormatDescriptionGetMediaSubType(fmt) == kCMVideoCodecType_H264) {
        size_t count = 0; int nalLength = 0;
        OSStatus fs = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, nullptr, nullptr, &count, &nalLength);
        cbFormatStatus.store((int)fs); cbNALHeaderLength.store(nalLength);
        if (fs == noErr) for (size_t i=0; i<count && i<32; ++i) {
            const uint8_t *param = nullptr; size_t len = 0;
            if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &param, &len, nullptr, nullptr) == noErr && param && len) {
                if ((param[0] & 31) == 7) cbSPS.store(true);
                if ((param[0] & 31) == 8) cbPPS.store(true);
            }
        }
    }
    cbReceived.store(true);
}
bool setProperty(CFStringRef key, CFTypeRef val) {
    OSStatus st = VTSessionSetProperty(encoder, key, val);
    TVLog(@"V8.2 H264 property %@ status=%d", (__bridge NSString *)key, (int)st);
    return st == noErr;
}
NSString *selectH264() {
    selectedFlagTrue = false;
    CFArrayRef entries = nullptr;
    OSStatus st = VTCopyVideoEncoderList(nullptr, &entries);
    TVLog(@"V8.2 H264 encoder-list status=%d count=%ld", (int)st,
          entries ? (long)CFArrayGetCount(entries) : 0L);
    if (st != noErr || !entries) {
        if (entries) CFRelease(entries);
        return nil;
    }
    NSString *selected = nil;
    NSString *unknown = nil;
    for (NSDictionary *entry in (__bridge NSArray *)entries) {
        NSNumber *codec = entry[(__bridge NSString *)kVTVideoEncoderList_CodecType];
        if (![codec isKindOfClass:NSNumber.class] || codec.unsignedIntValue != kCMVideoCodecType_H264) continue;
        NSString *encoderID = entry[(__bridge NSString *)kVTVideoEncoderList_EncoderID];
        id hardware = entry[(__bridge NSString *)kVTVideoEncoderList_IsHardwareAccelerated];
        bool known = hardware && CFGetTypeID((__bridge CFTypeRef)hardware) == CFBooleanGetTypeID();
        bool confirmed = known && CFEqual((__bridge CFTypeRef)hardware, kCFBooleanTrue);
        TVLog(@"V8.2 H264 candidate encoderID=%@ hardwareFlag=%@ confirmed=%d",
              encoderID ?: @"unavailable", hardware ?: @"missing", confirmed);
        if (![encoderID isKindOfClass:NSString.class] || !encoderID.length) continue;
        if (!selected && confirmed) selected = [encoderID copy];
        // Only the exact Apple AVC encoder observed on the user's A11 is eligible
        // for the bounded unknown-hardware compatibility probe.
        if (!known && !unknown && [encoderID isEqualToString:@"com.apple.videotoolbox.videoencoder.h264"])
            unknown = [encoderID copy];
    }
    CFRelease(entries);
    selectedFlagTrue = selected != nil;
    return selected ?: unknown;
}
bool setup(int w, int h) {
    if (encoder && w == encW && h == encH) return true;
    releaseEncoder();
    sessionChecked = false;
    selectedEncoderID = selectH264();
    if (!selectedEncoderID) {
        TVLog(@"V8.2 H264 no eligible H264 encoder; no automatic fallback");
        return false;
    }
    TVLog(@"V8.2 H264 selected encoderID=%@ hardware=%@", selectedEncoderID, selectedFlagTrue ? @"advertised" : @"unknown");
    NSDictionary *spec = @{(__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: selectedEncoderID};
    NSDictionary *attrs = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferWidthKey: @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(h),
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, kCMVideoCodecType_H264,
        (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)attrs, nullptr, output, nullptr, &encoder);
    TVLog(@"V8.2 H264 create status=%d size=%dx%d input=BGRA selectedEncoderID=%@", (int)st, w, h, selectedEncoderID);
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
    TVLog(@"V8.2 H264 prepare status=%d", (int)st);
    return st == noErr;
}
void checkHardware() {
    CFTypeRef encoderID = nullptr;
    OSStatus st = VTSessionCopyProperty(encoder, kVTCompressionPropertyKey_EncoderID,
                                        kCFAllocatorDefault, &encoderID);
    bool idMatches = st == noErr && encoderID && selectedEncoderID &&
              CFGetTypeID(encoderID) == CFStringGetTypeID() &&
              CFEqual(encoderID, (__bridge CFStringRef)selectedEncoderID);
    bool hw = selectedFlagTrue && idMatches;
    TVLog(@"V8.2 H264 hardware queryStatus=%d hardware=%@ selectedID=%@ encoderID=%@ idMatch=%d",
          (int)st, hw ? @"confirmed" : @"unknown", selectedEncoderID,
          encoderID ? (__bridge id)encoderID : @"unavailable", (int)idMatches);
    if (encoderID) CFRelease(encoderID);
    allHardwareConfirmed &= hw;
    allIDsMatch &= idMatches;
    sessionChecked = true;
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
        dispatch_async(worker, ^{ start = seconds(); cpuStart = cpuSeconds(); TVLog(@"V8.2 H264 BEGIN maxFrames=%d maxSeconds=%.0f fpsTarget=%d bitrate=%d noTransport=1", kMaxFrames, kMaxSeconds, kFPS, kBitrate); });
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
        dispatch_async(worker, ^{ TVLog(@"V8.2 H264 pixel allocation failed=%d", (int)cr); finish(@"pixel-allocation"); busy.store(false); });
        return;
    }
    cr = CVPixelBufferLockBaseAddress(pb, 0);
    if (cr != kCVReturnSuccess) {
        CFRelease(pb);
        dispatch_async(worker, ^{ TVLog(@"V8.2 H264 pixel lock failed=%d", (int)cr); finish(@"pixel-lock"); busy.store(false); });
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
                if (!setup(w,h)) finish(@"encoder-setup-failed");
                else {
                    cbStatus.store(0); cbBytes.store(0); cbReceived.store(false); cbKey.store(false); cbEndNs.store(0);
                    cbSPS.store(false); cbPPS.store(false); cbFormatStatus.store(-1); cbNALHeaderLength.store(0);
                    uint64_t begin = ticks();
                    ++submitted;
                    CMTime pts = CMTimeMakeWithSeconds(now - captureStart, 1000000);
                    VTEncodeInfoFlags flags = 0;
                    OSStatus st = VTCompressionSessionEncodeFrame(encoder, pb, pts, CMTimeMake(1,kFPS),
                                                                  nullptr, nullptr, &flags);
                    // Probe-only drain: guarantees one in-flight frame and bounds memory.
                    OSStatus drain = st == noErr ? VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid) : st;
                    if (st != noErr || drain != noErr || cbStatus.load() != noErr) {
                        TVLog(@"V8.2 H264 encode failure submit=%d drain=%d callback=%d", (int)st, (int)drain, cbStatus.load());
                        finish(@"encode-failed");
                    } else if (cbReceived.load() && cbBytes.load() > 0) {
                        ++outputCount;
                        totalBytes += cbBytes.load();
                        if (cbKey.load()) ++keyframes;
                        uint64_t end = cbEndNs.load();
                        double ms = end >= begin ? (end-begin)/1e6 : 0;
                        totalMs += ms; if (ms > maxMs) maxMs = ms;
                        bool firstForSession = !sessionChecked;
                        if (firstForSession) checkHardware();
                        anySPS |= cbSPS.load(); anyPPS |= cbPPS.load();
                        if (firstForSession || cbKey.load())
                            TVLog(@"V8.2 H264 format status=%d sps=%d pps=%d nalHeaderLength=%d",
                                  cbFormatStatus.load(), (int)cbSPS.load(), (int)cbPPS.load(), cbNALHeaderLength.load());
                        if (outputCount == 1 || outputCount % 30 == 0)
                            TVLog(@"V8.2 H264 frame=%d bytes=%zu key=%d encodeMs=%.2f", outputCount, cbBytes.load(), (int)cbKey.load(), ms);
                    } else {
                        TVLog(@"V8.2 H264 no encoded output submitted=%d flags=%u", submitted, (unsigned)flags);
                    }
                    if (submitted >= kMaxFrames) finish(@"frame-limit");
                }
            }
            CFRelease(pb);
            busy.store(false);
        }
    });
}
