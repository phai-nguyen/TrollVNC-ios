// SPDX-License-Identifier: GPL-2.0-only
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import "TV122Metal.h"
#import "TV122Geometry.h"
#import "TV123Native.h"
#import "Logging.h"

#include "TVMirrorLab.h"
#include <time.h>
#include <cstdlib>
#ifndef TV_MIRROR_BLIT
#define TV_MIRROR_BLIT 0
#endif

// Owner records are only accessed by setup and the serial capture path.
// Old and new pairs can coexist until rfbNewFramebuffer returns.
static id<MTLBuffer> labOwners[4];
static bool labNoBlit;
static bool labChecked[4];
static id<MTLBuffer> labBuffer(void *address) {
    for (unsigned i=0;i<4;i++)
        if (labOwners[i] && labOwners[i].contents==address) return labOwners[i];
    return nil;
}

bool tvLabFramePair(void **a,void **b,size_t w,size_t h,size_t size) {
    if (!TVMirrorLab::eligible(true,w,h,size) || size!=w*h*4) return false;
    unsigned freeSlots[2], count=0;
    for(unsigned i=0;i<4 && count<2;i++)
        if (!labOwners[i]) freeSlots[count++]=i;
    if (count!=2) return false;
    id<MTLDevice> d=MTLCreateSystemDefaultDevice();
    id<MTLBuffer> x=[d newBufferWithLength:size options:MTLResourceStorageModeShared];
    id<MTLBuffer> y=[d newBufferWithLength:size options:MTLResourceStorageModeShared];
    if (!x || !y || !x.contents || !y.contents) return false;
    memset(x.contents,0,size);
    memset(y.contents,0,size);
    labOwners[freeSlots[0]]=x;
    labOwners[freeSlots[1]]=y;
    *a=x.contents;
    *b=y.contents;
    TVLog(@"V10.34 RFB50 phase=mirrorPlan blit=%d shared=1 size=%zux%zu",(int)TV_MIRROR_BLIT,w,h);
    return true;
}

void tvLabFreeFrame(void *address) {
    if (!address) return;
    for(unsigned i=0;i<4;i++) {
        if (labOwners[i] && labOwners[i].contents==address) {
            labChecked[i]=false;
            labOwners[i]=nil;
            return;
        }
    }
    free(address);
}

static uint64_t labNow() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void labStats(bool gpu,bool shared,uint64_t start,uint64_t submit,uint64_t done,
                     uint64_t lock,uint64_t copy,uint64_t unlock,uint64_t finish) {
    // 120 completed frames on the same path. Exclude parity-check frames.
    struct Batch {
        uint64_t first,prep,wait,lock,copy,unlock,total;
        unsigned n;
        bool gpu,shared;
    };
    static Batch sum{};
    if (!sum.n || sum.gpu!=gpu || sum.shared!=shared || start-sum.first>4000000000ULL) {
        sum={};
        sum.first=start;
        sum.gpu=gpu;
        sum.shared=shared;
    }
    sum.prep+=submit-start; sum.wait+=done-submit;
    sum.lock+=lock; sum.copy+=copy; sum.unlock+=unlock;
    sum.total+=finish-start;
    if (++sum.n==120) {
        const double k=sum.n*1000000.0;
        TVLog(@"V10.34 RFB50 phase=mirrorLab gpu=%d shared=%d n=%u prepMs=%.3f commitWaitMs=%.3f lockMs=%.3f mirrorCpuMs=%.3f unlockMs=%.3f totalMs=%.3f",
              (int)gpu,(int)shared,sum.n,sum.prep/k,sum.wait/k,sum.lock/k,
              sum.copy/k,sum.unlock/k,sum.total/k);
        sum={};
    }
}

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
    TVLog(@"V10.34 RFB50 phase=metal path=cpu stage=%s status=%ld",stage,(long)code);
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
                TVLog(@"V10.34 RFB50 phase=metal stage=ready");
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
        const uint64_t labStart=labNow();
        const bool labFrame=TVMirrorLab::eligible(full,w,h,w*h*4);
        id<MTLBuffer> target=labFrame ? labBuffer(mirror) : nil;
        bool blitted=false;
        uint64_t labSubmit=0;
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
            // Blit the completed BGRA texture to the independent, packed RFB back
            // buffer in the same command buffer. CPU access waits for completion.
            if (TV_MIRROR_BLIT && !labNoBlit && target && target.device==device &&
                target.length>=w*h*4 && ![dst isFramebufferOnly] &&
                dst.pixelFormat==MTLPixelFormatBGRA8Unorm && dst.width==w && dst.height==h) {
                id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder];
                if (blit) {
                    [blit copyFromTexture:dst sourceSlice:0 sourceLevel:0
                            sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(w,h,1)
                                toBuffer:target destinationOffset:0
                   destinationBytesPerRow:w*4 destinationBytesPerImage:0];
                    [blit endEncoding];
                    blitted=true;
                }
            }
            labSubmit=labNow();
            [cb commit];
            // The capture surface is reused on the very next display tick.
            [cb waitUntilCompleted];
        }
        const uint64_t labDone=labNow();
        if (a) CFRelease(a);
        if (b) CFRelease(b);
        if (!enc || cb.status != MTLCommandBufferStatusCompleted) {
            CVPixelBufferRelease(out);
            return failMetal(enc ? "dispatch" : "texture",cb.error.code);
        }
        static unsigned blits;
        // Check new allocations, orientation changes, and periodic samples.
        unsigned index=4;
        if (blitted) for (unsigned i=0;i<4;i++)
            if (labOwners[i]==target) { index=i; break; }
        const bool parity=blitted && (index==4 || !labChecked[index] ||
                      verifiedTransform!=transform || ++blits%120==0);
        uint64_t lockNs=0, copyNs=0, unlockNs=0;
        if (!blitted || parity) {
            const uint64_t t0=labNow();
            result=CVPixelBufferLockBaseAddress(out,kCVPixelBufferLock_ReadOnly);
            if (result!=kCVReturnSuccess) {
                CVPixelBufferRelease(out);
                return failMetal("mirrorLock",result);
            }
            const auto *ptr=static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(out));
            const size_t stride=CVPixelBufferGetBytesPerRow(out);
            const uint64_t t1=labNow();
            const auto resultMirror=TVMirrorLab::copyOrCheck(
                static_cast<uint8_t *>(mirror),ptr,stride,w,h,parity);
            const uint64_t t2=labNow();
            CVPixelBufferUnlockBaseAddress(out,kCVPixelBufferLock_ReadOnly);
            lockNs=t1-t0; copyNs=t2-t1; unlockNs=labNow()-t2;
            if (resultMirror==TVMirrorLab::Invalid) {
                CVPixelBufferRelease(out);
                return failMetal("mirrorLayout",result);
            }
            if (parity) {
                if (resultMirror==TVMirrorLab::Repaired) labNoBlit=true;
                else if (index<4) labChecked[index]=true;
                TVLog(@"V10.34 RFB50 phase=mirrorCheck equal=%d repaired=%d",
                      (int)!labNoBlit,(int)labNoBlit);
            }
        }
        if (labFrame && !parity && verifiedTransform==transform)
            labStats(blitted,target!=nil,labStart,labSubmit,labDone,lockNs,copyNs,unlockNs,labNow());
        if (verifiedTransform!=transform &&
            !checkSamples(input,static_cast<uint8_t *>(mirror),w,h,q,full)) {
            CVPixelBufferRelease(out);
            return failMetal("verify",result);
        }
        if (verifiedTransform!=transform)
            TVLog(@"V10.34 RFB50 phase=metal stage=verified size=%zux%zu rotation=%d samples=81 native=%d",
                w,h,q,(int)full);
        verifiedTransform = transform;
        return out;
    }
}
