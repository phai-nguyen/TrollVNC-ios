// SPDX-License-Identifier: GPL-2.0-only
#import "TV104Wire.h"

typedef struct {
    CMSampleBufferRef sample;
    unsigned callbacks;
} TV104EncoderOutput;

static void tv104Encoded(void *context, void *source, OSStatus status,
                        VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
    TV104EncoderOutput *output = context;
    output->callbacks++;
    if (status == noErr && sample && CMSampleBufferDataIsReady(sample) &&
        !(flags & kVTEncodeInfo_FrameDropped) && !output->sample) {
        output->sample = (CMSampleBufferRef)CFRetain(sample);
    }
}

static BOOL tv104Draw(CVPixelBufferRef pixel, unsigned index) {
    if (CVPixelBufferLockBaseAddress(pixel, 0) != kCVReturnSuccess) return NO;
    uint8_t *base = CVPixelBufferGetBaseAddress(pixel);
    size_t stride = CVPixelBufferGetBytesPerRow(pixel);
    BOOL valid = base && stride >= TV104Width * 4;
    static const uint32_t colors[] = {
        0xff192343, 0xff378790, 0xffe2c759, 0xff385dc0, 0xffbc4d4d, 0xffeceef3
    };
    if (valid) {
        for (unsigned y = 0; y < TV104Height; y++) {
            uint32_t *row = (uint32_t *)(base + y * stride);
            for (unsigned x = 0; x < TV104Width; x++) {
                uint32_t color = colors[((x + index * 5) / 80 + y / 140) % 6];
                if (y >= TV104Height - 80) {
                    // The advancing progress bar makes repeated/frozen pictures visible.
                    color = x * TV104Frames < (index + 1) * TV104Width ? 0xffeceef3 : 0xff192343;
                }
                row[x] = color;
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(pixel, 0);
    return valid;
}

static NSData *tv104AnnexB(CMSampleBufferRef sample, BOOL requireIDR, BOOL *isIDR) {
    CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
    size_t sets = 0;
    int prefixBytes = 0;
    if (!format || CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format, 0, NULL, NULL, &sets, &prefixBytes) != noErr ||
        (prefixBytes != 1 && prefixBytes != 2 && prefixBytes != 4) || sets > 8) return nil;

    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    size_t length = block ? CMBlockBufferGetDataLength(block) : 0;
    if (!length || length > TV101_MAX_AU) return nil;

    NSMutableData *raw = [NSMutableData dataWithLength:length];
    if (CMBlockBufferCopyDataBytes(block, 0, length, raw.mutableBytes) != noErr) return nil;
    NSMutableData *annexB = [NSMutableData dataWithCapacity:length];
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
    const uint8_t *bytes = raw.bytes;
    size_t position = 0;
    while (position < length) {
        if ((size_t)prefixBytes > length - position) return nil;
        uint32_t n = 0;
        for (int i = 0; i < prefixBytes; i++) n = (n << 8) | bytes[position++];
        if (!n || n > length - position || (bytes[position] & 128)) return nil;
        unsigned type = bytes[position] & 31;
        if (type == 1 || type == 5 || type == 6 || type == 9) {
            if (annexB.length + sizeof(start) + n > TV101_MAX_AU) return nil;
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

static NSString *tv104Hex(const uint8_t digest[TV104DigestBytes]) {
    NSMutableString *hex = [NSMutableString stringWithCapacity:64];
    for (unsigned i = 0; i < TV104DigestBytes; i++) [hex appendFormat:@"%02x", digest[i]];
    return hex;
}

static unsigned tv104SendEncoded(TV102Socket wire, void (^log)(NSString *), BOOL (^cancelled)(void), BOOL (^drawFrame)(CVPixelBufferRef)) {
    VTCompressionSessionRef encoder = NULL;
    TV104EncoderOutput output = {0};
    NSDictionary *attributes = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    OSStatus status = VTCompressionSessionCreate(kCFAllocatorDefault, TV104Width, TV104Height,
        kCMVideoCodecType_H264, NULL, (__bridge CFDictionaryRef)attributes, NULL,
        tv104Encoded, &output, &encoder);
    NSDictionary *properties = @{
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime: @YES,
        (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering: @NO,
        (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel: (__bridge NSString *)kVTProfileLevel_H264_Baseline_AutoLevel,
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate: @3000000,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate: @(TV104FPS),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval: @(TV104FPS)
    };
    if (status == noErr && encoder) {
        for (NSString *property in properties) {
            status = VTSessionSetProperty(encoder, (__bridge CFStringRef)property,
                                          (__bridge CFTypeRef)properties[property]);
            if (status != noErr) break;
        }
        if (status == noErr) status = VTCompressionSessionPrepareToEncodeFrames(encoder);
    }
    CVPixelBufferPoolRef pool = status == noErr && encoder ? VTCompressionSessionGetPixelBufferPool(encoder) : NULL;
    NSDictionary *poolLimit = @{(__bridge NSString *)kCVPixelBufferPoolAllocationThresholdKey: @3};
    NSString *reason = pool ? @"complete" : @"encoder-setup";
    unsigned encoded = 0, sent = 0, resets = 0;
    uint64_t bytes = 0;
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    NSTimeInterval start = NSProcessInfo.processInfo.systemUptime;
    double encodeTotal = 0, encodeMax = 0;
    unsigned target = wire.live ? TV105FramesLimit : TV104Frames;
    int64_t deadline = tv102Milliseconds() + (wire.live ? 60000 : 30000);
    for (unsigned i = 0; pool && i < target && !cancelled(); i++) {
        @autoreleasepool {
            if (!tv102ReceiveRequest(wire, deadline)) { reason = @"update-request"; break; }
            double delay = start + (double)i / TV104FPS - NSProcessInfo.processInfo.systemUptime;
            if (delay > 0) usleep((useconds_t)(MIN(delay, 1.0 / TV104FPS) * 1000000));
            if (cancelled()) break;

            CVPixelBufferRef pixel = NULL;
            CVReturn result = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault,
                pool, (__bridge CFDictionaryRef)poolLimit, &pixel);
            if (result != kCVReturnSuccess || !pixel || !(drawFrame ? drawFrame(pixel) : tv104Draw(pixel, i))) {
                if (pixel) CVPixelBufferRelease(pixel);
                reason = @"frame-source";
                break;
            }
            BOOL reset = i == 0 || i == target / 2;
            NSDictionary *options = reset ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
            NSTimeInterval encodeStart = NSProcessInfo.processInfo.systemUptime;
            status = VTCompressionSessionEncodeFrame(encoder, pixel, CMTimeMake(i, TV104FPS),
                CMTimeMake(1, TV104FPS), (__bridge CFDictionaryRef)options, NULL, NULL);
            if (status == noErr) status = VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid);
            CVPixelBufferRelease(pixel);
            double encodeMS = (NSProcessInfo.processInfo.systemUptime - encodeStart) * 1000;
            BOOL idr = NO;
            NSData *payload = status == noErr && output.sample && output.callbacks == i + 1
                ? tv104AnnexB(output.sample, reset, &idr) : nil;
            if (output.sample) {
                CFRelease(output.sample);
                output.sample = NULL;
            }
            if (!payload.length) { reason = @"encode-or-annexb"; break; }
            encoded++;
            encodeTotal += encodeMS;
            encodeMax = MAX(encodeMax, encodeMS);
            uint8_t header[TV104HeaderBytes];
            tv104WriteHeader(header, (uint32_t)payload.length, reset ? (i ? 1 : 2) : 0);
            NSMutableData *packet = [NSMutableData dataWithBytes:header length:sizeof(header)];
            [packet appendData:payload];
            if (!tv102Write(wire, packet.bytes, packet.length, deadline)) { reason = @"update-send"; break; }
            CC_SHA256_Update(&hash, payload.bytes, (CC_LONG)payload.length);
            bytes += payload.length;
            sent++;
            resets += reset;
            if (reset) log([NSString stringWithFormat:@"RESET frame=%u idr=%d", sent, idr]);
        }
    }
    if (encoder) {
        VTCompressionSessionInvalidate(encoder);
        CFRelease(encoder);
    }
    if (output.sample) CFRelease(output.sample);
    uint8_t digest[TV104DigestBytes];
    CC_SHA256_Final(digest, &hash);
    BOOL end = !cancelled() && sent == target && tv104Finish(
        wire, 1, sent, bytes, digest, tv102Milliseconds() + 5000);
    if (sent == target && !end) reason = @"end-unconfirmed";
    BOOL stopped = cancelled();
    if (stopped) reason = @"cancelled";
    BOOL pass = end && !stopped;
    if (wire.live && tv102Milliseconds() >= deadline && !end && !stopped) reason = @"session-timeout";
    log([NSString stringWithFormat:@"SUMMARY result=%@ reason=%@ encoded=%u sent=%u/%u updates=%u callbacks=%u resets=%u bitstreamBytes=%llu bitstreamSHA256=%@ endVerified=%d codecStatus=%d avgEncodeMs=%.2f maxEncodeMs=%.2f elapsed=%.3fs hardwareActive=unknown",
        pass ? @"PASS" : stopped ? @"CANCELLED" : @"FAIL", reason, encoded, sent, target, sent,
        output.callbacks, resets, (unsigned long long)bytes, tv104Hex(digest), end, (int)status,
        encoded ? encodeTotal / encoded : 0, encodeMax, NSProcessInfo.processInfo.systemUptime - start]);
    return pass ? sent : 0;
}
