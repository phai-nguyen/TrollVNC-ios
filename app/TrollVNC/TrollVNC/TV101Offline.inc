// SPDX-License-Identifier: GPL-2.0-only
// Identical on A11/A14. Local fixture only; no capture, sockets or input APIs.
#import <UIKit/UIKit.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CommonCrypto/CommonDigest.h>
#import "TV101OpenH264.h"
#import "TV101Fixture.inc"

static NSString *tv101SHA(NSData *data) {
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes,(CC_LONG)data.length,hash);
    NSMutableString *s=[NSMutableString stringWithCapacity:64];
    for (unsigned i=0;i<sizeof(hash);i++) [s appendFormat:@"%02x",hash[i]];
    return s;
}
typedef struct {
    unsigned callbacks,images,errors;
    CVPixelBufferRef last;
} TV101Output;
static void tv101Decoded(void *ref, void *frame, OSStatus status, VTDecodeInfoFlags flags,
                        CVImageBufferRef image, CMTime pts, CMTime duration) {
    TV101Output *o=ref; o->callbacks++;
    if (status!=noErr || !image || (flags&kVTDecodeInfo_FrameDropped) ||
        CVPixelBufferGetWidth(image)!=628 || CVPixelBufferGetHeight(image)!=1116) {o->errors++;return;}
    o->images++;
    if (o->last) CVPixelBufferRelease(o->last);
    o->last=CVPixelBufferRetain(image);
}
// Runs synchronously on the caller's diagnostic worker. Completion/UI stay on main.
static BOOL TV101RunFixture(NSString *role, void (^say)(NSString *), BOOL (^cancelled)(void),
                           UIImage **preview, NSString **summary) {
    NSString *runID=NSUUID.UUID.UUIDString;
    void (^log)(NSString *)=^(NSString *s){if(say)say([NSString stringWithFormat:@"V10.1 OFFLINE caseID=%s runID=%@ %@",TV101_CASE_ID,runID,s]);};
    NSData *encoded=[NSData dataWithBytes:tv101FixtureBase64 length:sizeof(tv101FixtureBase64)-1];
    NSData *data=[[NSData alloc]initWithBase64EncodedData:encoded options:0];
    NSString *sha=tv101SHA(data?:[NSData data]);
    BOOL integrity=data.length>24 && data.length<=TV101_MAX_BYTES && [sha isEqualToString:@TV101_FIXTURE_SHA];
    log([NSString stringWithFormat:@"BEGIN role=%@ os=%@ source=frozen-synthetic encoding=50 network=none hardwareSupported=%d hardwareActive=unknown",role,UIDevice.currentDevice.systemVersion,VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)]);
    log([NSString stringWithFormat:@"fixtureBytes=%lu fixtureSHA256=%@ integrity=%d",(unsigned long)data.length,sha,integrity]);
    // Verify the integrity gate and actual reader reject changed/truncated input.
    BOOL negative=NO;
    if (integrity) {
        NSMutableData *changed=[data mutableCopy]; ((uint8_t *)changed.mutableBytes)[changed.length-1]^=1;
        size_t p=0; TV101Rect r={0};
        negative=![tv101SHA(changed) isEqualToString:@TV101_FIXTURE_SHA] && tv101ReadUpdate(data.bytes,23,&p,&r)==-1;
    }
    log([NSString stringWithFormat:@"negativeChecks=%@ checks=sha-mutation,truncated-header",negative?@"PASS":@"FAIL"]);
    VTDecompressionSessionRef session=NULL; CMVideoFormatDescriptionRef fmt=NULL;
    TV101Output out={0}; NSData *sps=nil,*pps=nil;
    unsigned updates=0,frames=0,controls=0,resetAll=0,resetContext=0,unknown=0;
    double sumMs=0,maxMs=0; NSTimeInterval start=NSProcessInfo.processInfo.systemUptime;
    NSMutableData *bitstream=[NSMutableData data]; size_t pos=0;
    NSString *reason=integrity&&negative?@"complete":@"fixture-integrity";
    BOOL failed=!integrity||!negative,stopped=NO;
    int read=0;
    while (!failed) {
        if ((cancelled&&cancelled()) || NSProcessInfo.processInfo.systemUptime-start>20) {
            stopped=YES;reason=@"cancelled-or-timeout";break;
        }
        TV101Rect rect={0}; read=tv101ReadUpdate(data.bytes,data.length,&pos,&rect);
        if (read==0) break;
        if (read<0 || ++updates>122) {failed=YES;reason=@"update-framing";break;}
        if (rect.flags&~3U) unknown++;
        if (rect.flags&3U) {
            // Apply flags before handling even an empty payload. Single context subset.
            if (rect.flags&2U) resetAll++;
            if (rect.flags&1U) resetContext++;
            if (session) {VTDecompressionSessionInvalidate(session);CFRelease(session);session=NULL;}
            if (fmt) {CFRelease(fmt);fmt=NULL;}
            sps=nil;pps=nil;
        }
        if (!rect.length) {controls++;continue;}
        [bitstream appendBytes:rect.data length:rect.length];
        NSMutableData *avc=[NSMutableData data];size_t npos=0;const uint8_t *nal=NULL;size_t nbytes=0;
        BOOL vcl=NO,idr=NO;int nr=0;
        while ((nr=tv101ReadNAL(rect.data,rect.length,&npos,&nal,&nbytes))==1) {
            unsigned type=nal[0]&31;
            if (type==7 || type==8) {
                NSData *set=[NSData dataWithBytes:nal length:nbytes];
                NSData *previous=type==7?sps:pps;
                if (nbytes>65536 || (previous&&![previous isEqualToData:set])) {failed=YES;reason=@"parameter-set-change";break;}
                if(type==7)sps=set;else pps=set;
            } else if (type==1 || type==5 || type==6) {
                uint32_t length=CFSwapInt32HostToBig((uint32_t)nbytes);
                [avc appendBytes:&length length:4];[avc appendBytes:nal length:nbytes];
                vcl|=type==1||type==5;idr|=type==5;
            } else if (type!=9) {failed=YES;reason=@"nal-outside-fixture-subset";break;}
        }
        if (failed) break;
        if (nr<0 || !vcl || !sps || !pps || frames>=120 || (!session&&!idr)) {failed=YES;reason=@"annexb-or-context";break;}
        OSStatus st=noErr;
        if (!session) {
            const uint8_t *sets[]={sps.bytes,pps.bytes}; size_t sizes[]={sps.length,pps.length};
            st=CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault,2,sets,sizes,4,&fmt);
            if(st==noErr&&fmt) {
                CMVideoDimensions d=CMVideoFormatDescriptionGetDimensions(fmt);
                if(d.width!=628||d.height!=1116)st=-1;
            } else st=-1;
            NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
            VTDecompressionOutputCallbackRecord cb={tv101Decoded,&out};
            if(st==noErr)st=VTDecompressionSessionCreate(kCFAllocatorDefault,fmt,NULL,(__bridge CFDictionaryRef)attrs,&cb,&session);
            if(st!=noErr||!session) {failed=YES;reason=@"decoder-create";log([NSString stringWithFormat:@"decoderStatus=%d",(int)st]);break;}
        }
        CMBlockBufferRef block=NULL;CMSampleBufferRef sample=NULL;
        st=CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault,NULL,avc.length,kCFAllocatorDefault,NULL,0,avc.length,0,&block);
        if(st==noErr)st=CMBlockBufferReplaceDataBytes(avc.bytes,block,0,avc.length);
        CMSampleTimingInfo timing={CMTimeMake(1,30),CMTimeMake(frames,30),CMTimeMake(frames,30)};size_t size=avc.length;
        if(st==noErr)st=CMSampleBufferCreateReady(kCFAllocatorDefault,block,fmt,1,1,&timing,1,&size,&sample);
        if(st==noErr&&sample&&!idr) {
            CFArrayRef a=CMSampleBufferGetSampleAttachmentsArray(sample,true);
            if(a&&CFArrayGetCount(a))CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(a,0),kCMSampleAttachmentKey_NotSync,kCFBooleanTrue);
        }
        unsigned before=out.images;NSTimeInterval t=NSProcessInfo.processInfo.systemUptime;
        if(st==noErr&&sample)st=VTDecompressionSessionDecodeFrame(session,sample,0,NULL,NULL);
        else st=-1;
        OSStatus drain=VTDecompressionSessionWaitForAsynchronousFrames(session);
        double ms=(NSProcessInfo.processInfo.systemUptime-t)*1000;
        if(sample)CFRelease(sample);if(block)CFRelease(block);
        if(st!=noErr||drain!=noErr||out.errors||out.images!=before+1) {failed=YES;reason=@"decode";log([NSString stringWithFormat:@"decodeStatus=%d drainStatus=%d",(int)st,(int)drain]);break;}
        frames++;sumMs+=ms;maxMs=MAX(maxMs,ms);
        if(frames==1||frames%30==0)log([NSString stringWithFormat:@"frame=%u payloadSHA256=%@ decoded=%u",frames,tv101SHA([NSData dataWithBytes:rect.data length:rect.length]),out.images]);
    }
    if(session){VTDecompressionSessionInvalidate(session);CFRelease(session);}
    if(fmt)CFRelease(fmt);
    if(preview)*preview=nil;
    if(out.last){
        if(preview){CGImageRef cg=NULL;if(VTCreateCGImageFromCVPixelBuffer(out.last,NULL,&cg)==noErr&&cg){*preview=[UIImage imageWithCGImage:cg];CGImageRelease(cg);}}
        CVPixelBufferRelease(out.last);
    }
    NSString *streamSHA=tv101SHA(bitstream);
    BOOL streamOK=[streamSHA isEqualToString:@TV101_STREAM_SHA];
    BOOL pass=!failed&&!stopped&&read==0&&pos==data.length&&updates==122&&frames==120&&out.images==120&&out.callbacks==120&&!out.errors&&controls==2&&resetAll==1&&resetContext==4&&unknown==1&&streamOK;
    if(!pass&&[reason isEqualToString:@"complete"])reason=@"count-or-bitstream";
    log([NSString stringWithFormat:@"SUMMARY result=%@ reason=%@ fixtureSHA256=%@ bitstreamSHA256=%@ integrity=%d bitstreamIntegrity=%d updates=%u decoded=%u/120 callbacks=%u errors=%u controls=%u resetAll=%u resetContext=%u ignoredFlagUpdates=%u avgDecodeMs=%.2f maxDecodeMs=%.2f elapsed=%.3fs hardwareActive=unknown network=none",pass?@"PASS":stopped?@"CANCELLED":@"FAIL",reason,sha,streamSHA,integrity,streamOK,updates,out.images,out.callbacks,out.errors,controls,resetAll,resetContext,unknown,frames?sumMs/frames:0,maxMs,NSProcessInfo.processInfo.systemUptime-start]);
    if(summary)*summary=[NSString stringWithFormat:@"%@ · Open H.264 50 · %u/120 khung\nMã đối chiếu: %s\nSHA-256: %@\nHardware active: chưa xác minh",pass?@"PASS":stopped?@"Đã dừng":@"FAIL",out.images,TV101_CASE_ID,sha];
    return pass;
}
