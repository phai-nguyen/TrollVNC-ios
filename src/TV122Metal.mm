// SPDX-License-Identifier: GPL-2.0-only
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import "TV122Metal.h"
#import "TV122Geometry.h"
#import "TV123Native.h"
#import "Logging.h"

static const char * const kHalfSource =
#include "TV122Half.inc"
;

static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLComputePipelineState> pipeline;
static CVMetalTextureCacheRef cache;
static CVPixelBufferPoolRef pool;
static size_t poolWidth, poolHeight;
static bool preparing, disabled;
static int verifiedTransform = -1;

bool tv123MetalDisabled(void) { return disabled; }
bool tv122MetalReady(void) { return pipeline && !disabled; }

static CVPixelBufferRef failMetal(const char *stage, NSInteger code) {
    // A background GPU denial, unsupported IOSurface or bad shader must
    // never stall an RFB session or cause repeated work on the main queue.
    disabled = true;
    TVLog(@"V10.29.1 RFB50 phase=metal path=cpu stage=%s status=%ld",stage,(long)code);
    if (pool) CVPixelBufferPoolRelease(pool);
    if (cache) CFRelease(cache);
    pool = NULL;
    cache = NULL;
    pipeline = nil;
    queue = nil;
    device = nil;
    return NULL;
}

static void prepareMetal(void) {
    if (preparing || disabled || pipeline) return;
    preparing = true;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        @autoreleasepool {
            id<MTLDevice> d = MTLCreateSystemDefaultDevice();
            NSError *error = nil;
            NSString *source = [NSString stringWithUTF8String:kHalfSource];
            id<MTLLibrary> lib = [d newLibraryWithSource:source options:nil error:&error];
            id<MTLFunction> fn = [lib newFunctionWithName:@"tv122Half"];
            id<MTLComputePipelineState> p = fn ? [d newComputePipelineStateWithFunction:fn error:&error] : nil;
            id<MTLCommandQueue> commands = p ? [d newCommandQueue] : nil;
            const NSInteger code = error.code;
            dispatch_async(dispatch_get_main_queue(), ^{
                preparing = false;
                if (!commands || !p) {
                    failMetal("pipeline",code);
                    return;
                }
                device = d;
                queue = commands;
                pipeline = p;
                TVLog(@"V10.29.1 RFB50 phase=metal stage=ready");
            });
        }
    });
}

static bool preparePool(size_t w, size_t h) {
    if (!cache && CVMetalTextureCacheCreate(NULL,NULL,device,NULL,&cache) != kCVReturnSuccess)
        return false;
    if (pool && w == poolWidth && h == poolHeight) return true;
    if (pool) CVPixelBufferPoolRelease(pool);
    pool = NULL;
    CVMetalTextureCacheFlush(cache,0);
    verifiedTransform = -1;
    poolWidth = w;
    poolHeight = h;
    NSDictionary *attrs = @{
        (__bridge NSString *)kCVPixelBufferWidthKey: @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(h),
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey: @YES,
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{}
    };
    return CVPixelBufferPoolCreate(NULL,NULL,(__bridge CFDictionaryRef)attrs,&pool)==kCVReturnSuccess;
}

static CVMetalTextureRef makeTexture(CVPixelBufferRef pixel, MTLTextureUsage usage) {
    CVMetalTextureRef texture = NULL;
    NSDictionary *options = @{(__bridge NSString *)kCVMetalTextureUsage:@(usage)};
    CVReturn result = CVMetalTextureCacheCreateTextureFromImage(NULL,cache,pixel,
        (__bridge CFDictionaryRef)options, MTLPixelFormatBGRA8Unorm,
        CVPixelBufferGetWidth(pixel),CVPixelBufferGetHeight(pixel),0,&texture);
    return result == kCVReturnSuccess ? texture : NULL;
}

// Verify the actual BGRA output on every size, path or rotation change.
// Include the final replicated row and column at native scale.
static bool checkSamples(CVPixelBufferRef input, const uint8_t *dst, size_t w, size_t h, int q, bool full) {
    if (CVPixelBufferLockBaseAddress(input,kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
        return false;
    const size_t sw=CVPixelBufferGetWidth(input), sh=CVPixelBufferGetHeight(input);
    const size_t row=CVPixelBufferGetBytesPerRow(input);
    const auto *base=static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(input));
    bool ok = base && row>=4*sw;
    for (size_t j=0; ok && j<=8; ++j) for (size_t i=0; ok && i<=8; ++i) {
        const size_t x=i*(w-1)/8, y=j*(h-1)/8;
        if (full) {
            size_t u,v;
            tv123Source(sw,sh,q,x,y,u,v);
            ok = memcmp(dst+4*(y*w+x),base+v*row+4*u,4)==0;
            continue;
        }
        const size_t a=tv116Pair(x,q&1?sh:sw,w), b=tv116Pair(y,q&1?sw:sh,h);
        const size_t u=q==1 ? b : q==2 ? sw-2-a : q==3 ? sw-2-b : a;
        const size_t v=q==1 ? sh-2-a : q==2 ? sh-2-b : q==3 ? a : b;
        const uint8_t *p=base + v*row + u*4;
        for (size_t c=0;c<4;c++) {
            int ref=(p[c]+p[c+4]+p[row+c]+p[row+c+4]+2)/4;
            if (dst[4*(y*w+x)+c]!=ref) ok=false;
        }
    }
    CVPixelBufferUnlockBaseAddress(input,kCVPixelBufferLock_ReadOnly);
    return ok;
}

CVPixelBufferRef tv122MetalFrame(CVPixelBufferRef input, int q, size_t w, size_t h, void *mirror, bool full) {
    if (disabled || !input || !mirror || CVPixelBufferGetPixelFormatType(input)!=kCVPixelFormatType_32BGRA ||
        !CVPixelBufferGetIOSurface(input)) return NULL;
    const size_t sw=CVPixelBufferGetWidth(input), sh=CVPixelBufferGetHeight(input);
    if (!(full ? tv123Layout(sw,sh,w,h,q) : tv122HalfLayout(sw,sh,w,h,q))) return NULL;
    const int transform = q | (full ? 4 : 0);
    if (!pipeline) { prepareMetal(); return NULL; }
    @autoreleasepool {
        if (!preparePool(w,h)) return failMetal("pool",0);
        CVPixelBufferRef out = NULL;
        NSDictionary *limit = @{(__bridge NSString *)kCVPixelBufferPoolAllocationThresholdKey:@3};
        CVReturn result = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL,pool,
                                                (__bridge CFDictionaryRef)limit,&out);
        if (result == kCVReturnWouldExceedAllocationThreshold) return NULL;
        if (result != kCVReturnSuccess || !out) return failMetal("allocate",result);
        CVMetalTextureRef a = makeTexture(input,MTLTextureUsageShaderRead);
        CVMetalTextureRef b = makeTexture(out,MTLTextureUsageShaderWrite);
        id<MTLTexture> src = a ? CVMetalTextureGetTexture(a) : nil;
        id<MTLTexture> dst = b ? CVMetalTextureGetTexture(b) : nil;
        id<MTLCommandBuffer> cb = src && dst ? [queue commandBuffer] : nil;
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        if (enc) {
            uint32_t rotation = (uint32_t)transform;
            [enc setComputePipelineState:pipeline];
            [enc setTexture:src atIndex:0];
            [enc setTexture:dst atIndex:1];
            [enc setBytes:&rotation length:sizeof(rotation) atIndex:0];
            [enc dispatchThreadgroups:MTLSizeMake((w+15)/16,(h+7)/8,1)
                threadsPerThreadgroup:MTLSizeMake(16,8,1)];
            [enc endEncoding];
            [cb commit];
            // The capture surface is reused on the very next display tick.
            [cb waitUntilCompleted];
        }
        if (a) CFRelease(a);
        if (b) CFRelease(b);
        if (!enc || cb.status != MTLCommandBufferStatusCompleted) {
            CVPixelBufferRelease(out);
            return failMetal(enc ? "dispatch" : "texture",cb.error.code);
        }
        // RFB requires a tight CPU-readable image even if VideoToolbox
        // rejects this same frame. Never alias a surface reused by capture.
        result=CVPixelBufferLockBaseAddress(out,kCVPixelBufferLock_ReadOnly);
        const auto *ptr = result==kCVReturnSuccess ?
            static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(out)) : nullptr;
        size_t stride = CVPixelBufferGetBytesPerRow(out);
        if (ptr && stride >= w*4) {
            for (size_t y=0;y<h;++y)
                memcpy(static_cast<uint8_t *>(mirror)+y*w*4,ptr+y*stride,w*4);
        }
        if (result==kCVReturnSuccess) CVPixelBufferUnlockBaseAddress(out,kCVPixelBufferLock_ReadOnly);
        if (!ptr || stride<w*4 || (verifiedTransform!=transform &&
            !checkSamples(input,static_cast<uint8_t *>(mirror),w,h,q,full))) {
            CVPixelBufferRelease(out);
            return failMetal("verify",result);
        }
        if (verifiedTransform!=transform)
            TVLog(@"V10.29.1 RFB50 phase=metal stage=verified size=%zux%zu rotation=%d samples=81 native=%d",
                w,h,q,(int)full);
        verifiedTransform = transform;
        return out;
    }
}
