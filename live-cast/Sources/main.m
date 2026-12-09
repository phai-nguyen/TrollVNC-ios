// SPDX-License-Identifier: GPL-2.0-only
#import <UIKit/UIKit.h>
#import <MultipeerConnectivity/MultipeerConnectivity.h>
#import <ReplayKit/ReplayKit.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreImage/CoreImage.h>
#import <Accelerate/Accelerate.h>
#include <math.h>
#include <string.h>
#include <stdint.h>

static NSString *const Service=@"tvnc-v9-live2";
static void put32(NSMutableData *d,uint32_t n){uint8_t b[]={n>>24,n>>16,n>>8,n};[d appendBytes:b length:4];}
static BOOL get32(NSData *d,NSUInteger *p,uint32_t *n){
    if(*p>d.length||d.length-*p<4)return NO;
    const uint8_t *b=(const uint8_t *)d.bytes+*p;
    *n=((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];*p+=4;return YES;
}
static NSData *field(NSData *d,NSUInteger *p,uint32_t cap){
    uint32_t n=0;if(!get32(d,p,&n)||!n||n>cap||n>d.length-*p)return nil;
    NSData *x=[d subdataWithRange:NSMakeRange(*p,n)];*p+=n;return x;
}
static void putField(NSMutableData *d,NSData *x){put32(d,(uint32_t)x.length);[d appendData:x];}
typedef struct { CMSampleBufferRef sample; OSStatus status; } LiveOutput;
static void encoded(void *ref,void *frame,OSStatus status,VTEncodeInfoFlags flags,CMSampleBufferRef sample){
    LiveOutput *out=ref;out->status=status;
    if(status==noErr&&sample&&!(flags&kVTEncodeInfo_FrameDropped)&&CMSampleBufferDataIsReady(sample)){
        if(out->sample)CFRelease(out->sample);out->sample=(CMSampleBufferRef)CFRetain(sample);
    }
}
static BOOL validAU(NSData *d,BOOL first){
    NSUInteger p=0;BOOL vcl=NO,idr=NO;
    while(p<d.length){
        uint32_t n=0;if(!get32(d,&p,&n)||!n||n>d.length-p)return NO;
        unsigned t=((const uint8_t*)d.bytes)[p]&31;
        if(t==1||t==5)vcl=YES;if(t==5)idr=YES;p+=n;
    }
    return vcl&&(!first||idr);
}

@interface LiveCodec : NSObject
@property(nonatomic,strong) NSData *sps,*pps,*au;
@property(nonatomic,strong) CIContext *ci;
@property(nonatomic) double resizeMs,encodeMs,packMs;
@property(nonatomic) int targetFPS;
@property(nonatomic) BOOL preferVImage,usedVImage;
@property(nonatomic,strong) CIImage *black;
@property(nonatomic,copy) NSString *error;
- (BOOL)prepare;
- (BOOL)encode:(CVPixelBufferRef)source pts:(CMTime)pts first:(BOOL)first;
@end
@implementation LiveCodec {
    VTCompressionSessionRef _encoder;
    LiveOutput _encoded;
    CGColorSpaceRef _colorSpace;
    CVPixelBufferPoolRef _pool;
}
- (void)dealloc{
    if(_encoder){VTCompressionSessionInvalidate(_encoder);CFRelease(_encoder);}
    if(_encoded.sample)CFRelease(_encoded.sample);
    if(_colorSpace)CGColorSpaceRelease(_colorSpace);
    if(_pool)CVPixelBufferPoolRelease(_pool);
}
- (BOOL)prepare{
    NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),(__bridge NSString*)kCVPixelBufferWidthKey:@628,(__bridge NSString*)kCVPixelBufferHeightKey:@1116,(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    OSStatus st=VTCompressionSessionCreate(kCFAllocatorDefault,628,1116,kCMVideoCodecType_H264,NULL,(__bridge CFDictionaryRef)attrs,NULL,encoded,&_encoded,&_encoder);
    if(st!=noErr||!_encoder){_error=[NSString stringWithFormat:@"encoder-create=%d",(int)st];return NO;}
    NSDictionary *props=@{(__bridge NSString*)kVTCompressionPropertyKey_RealTime:@YES,(__bridge NSString*)kVTCompressionPropertyKey_AllowFrameReordering:@NO,(__bridge NSString*)kVTCompressionPropertyKey_ProfileLevel:(__bridge NSString*)kVTProfileLevel_H264_Baseline_AutoLevel,(__bridge NSString*)kVTCompressionPropertyKey_AverageBitRate:@3000000,(__bridge NSString*)kVTCompressionPropertyKey_ExpectedFrameRate:@(_targetFPS),(__bridge NSString*)kVTCompressionPropertyKey_MaxKeyFrameInterval:@(_targetFPS),(__bridge NSString*)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration:@1};
    for(NSString *key in props){
        st=VTSessionSetProperty(_encoder,(__bridge CFStringRef)key,(__bridge CFTypeRef)props[key]);
        if(st!=noErr){_error=[NSString stringWithFormat:@"property %@=%d",key,(int)st];return NO;}
    }
    st=VTCompressionSessionPrepareToEncodeFrames(_encoder);
    if(st!=noErr){_error=[NSString stringWithFormat:@"prepare=%d",(int)st];return NO;}
    NSDictionary *poolAttrs=@{(__bridge NSString*)kCVPixelBufferPoolMinimumBufferCountKey:@2};
    CVReturn cv=CVPixelBufferPoolCreate(kCFAllocatorDefault,(__bridge CFDictionaryRef)poolAttrs,(__bridge CFDictionaryRef)attrs,&_pool);
    _ci=[CIContext contextWithOptions:nil];_colorSpace=CGColorSpaceCreateDeviceRGB();
    _black=[[CIImage imageWithColor:[CIColor colorWithRed:0 green:0 blue:0 alpha:1]] imageByCroppingToRect:CGRectMake(0,0,628,1116)];
    if(cv!=kCVReturnSuccess||!_pool||!_ci||!_colorSpace){_error=@"pool/context";return NO;}
    return YES;
}
- (BOOL)extract:(BOOL)first{
    CMSampleBufferRef sample=_encoded.sample;
    if(!sample)return NO;
    CMFormatDescriptionRef fmt=CMSampleBufferGetFormatDescription(sample);
    size_t count=0;int nal=0;
    if(!fmt||CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt,0,NULL,NULL,&count,&nal)!=noErr||nal!=4||count>32)return NO;
    NSData *sps=nil,*pps=nil;
    for(size_t i=0;i<count;i++){
        const uint8_t *bytes=NULL;size_t n=0;
        if(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt,i,&bytes,&n,NULL,NULL)!=noErr||!bytes||!n||n>65536)continue;
        unsigned t=bytes[0]&31;if(t==7)sps=[NSData dataWithBytes:bytes length:n];if(t==8)pps=[NSData dataWithBytes:bytes length:n];
    }
    if(!sps||!pps)return NO;
    if(_sps&&(![_sps isEqualToData:sps]||![_pps isEqualToData:pps]))return NO;
    _sps=sps;_pps=pps;
    CMBlockBufferRef block=CMSampleBufferGetDataBuffer(sample);
    size_t len=block?CMBlockBufferGetDataLength(block):0;
    if(!len||len>2*1024*1024)return NO;
    NSMutableData *raw=[NSMutableData dataWithLength:len];
    if(CMBlockBufferCopyDataBytes(block,0,len,raw.mutableBytes)!=noErr)return NO;
    NSMutableData *au=[NSMutableData data];NSUInteger pos=0;
    while(pos<raw.length){
        uint32_t n=0;if(!get32(raw,&pos,&n)||!n||n>raw.length-pos)return NO;
        unsigned t=((const uint8_t*)raw.bytes)[pos]&31;
        if(t==1||t==5||t==6){put32(au,n);[au appendBytes:(const uint8_t*)raw.bytes+pos length:n];}
        else if(t!=7&&t!=8&&t!=9&&t!=12)return NO;
        pos+=n;
    }
    if(!validAU(au,first))return NO;
    _au=au;return YES;
}
- (BOOL)encode:(CVPixelBufferRef)source pts:(CMTime)pts first:(BOOL)first{
    _au=nil;_error=nil;
    size_t sw=CVPixelBufferGetWidth(source),sh=CVPixelBufferGetHeight(source);
    if(!sw||!sh||sw>sh){_error=@"portrait-required";return NO;}
    NSTimeInterval begin=NSProcessInfo.processInfo.systemUptime;
    CVPixelBufferRef pb=NULL;
    NSDictionary *aux=@{(__bridge NSString*)kCVPixelBufferPoolAllocationThresholdKey:@3};
    CVReturn cv=CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault,_pool,(__bridge CFDictionaryRef)aux,&pb);
    if(cv!=kCVReturnSuccess||!pb){if(pb)CFRelease(pb);_error=[NSString stringWithFormat:@"pool=%d",(int)cv];return NO;}
    _usedVImage=NO;
    // Experimental CPU resize only for matching aspect and BGRA; preserve CI letterbox fallback.
    if(_preferVImage && CVPixelBufferGetPixelFormatType(source)==kCVPixelFormatType_32BGRA &&
       fabs((double)sw/sh-628.0/1116.0)<0.001 &&
       CVPixelBufferLockBaseAddress(source,kCVPixelBufferLock_ReadOnly)==kCVReturnSuccess){
        if(CVPixelBufferLockBaseAddress(pb,0)==kCVReturnSuccess){
            vImage_Buffer src={CVPixelBufferGetBaseAddress(source),sh,sw,CVPixelBufferGetBytesPerRow(source)};
            vImage_Buffer dst={CVPixelBufferGetBaseAddress(pb),1116,628,CVPixelBufferGetBytesPerRow(pb)};
            if(src.data&&dst.data)_usedVImage=vImageScale_ARGB8888(&src,&dst,NULL,kvImageNoFlags)==kvImageNoError;
            CVPixelBufferUnlockBaseAddress(pb,0);
        }
        CVPixelBufferUnlockBaseAddress(source,kCVPixelBufferLock_ReadOnly);
    }
    if(!_usedVImage){
    CIImage *image=[CIImage imageWithCVPixelBuffer:source];
    CGRect rect=CGRectMake(0,0,628,1116);
    CGFloat scale=MIN(628.0/sw,1116.0/sh);
    image=[image imageByApplyingTransform:CGAffineTransformMakeScale(scale,scale)];
    CGRect e=image.extent;
    image=[image imageByApplyingTransform:CGAffineTransformMakeTranslation((628-e.size.width)/2-e.origin.x,(1116-e.size.height)/2-e.origin.y)];
    [_ci render:[[image imageByCompositingOverImage:_black] imageByCroppingToRect:rect] toCVPixelBuffer:pb bounds:rect colorSpace:_colorSpace];
    }
    _resizeMs=(NSProcessInfo.processInfo.systemUptime-begin)*1000;
    if(_encoded.sample){CFRelease(_encoded.sample);_encoded.sample=NULL;}_encoded.status=noErr;
    begin=NSProcessInfo.processInfo.systemUptime;
    VTEncodeInfoFlags flags=0;
    NSDictionary *opts=first?@{(__bridge NSString*)kVTEncodeFrameOptionKey_ForceKeyFrame:@YES}:nil;
    OSStatus st=VTCompressionSessionEncodeFrame(_encoder,pb,pts,CMTimeMake(1,_targetFPS),(__bridge CFDictionaryRef)opts,NULL,&flags);
    OSStatus drain=st==noErr?VTCompressionSessionCompleteFrames(_encoder,kCMTimeInvalid):st;
    CVPixelBufferRelease(pb);
    _encodeMs=(NSProcessInfo.processInfo.systemUptime-begin)*1000;
    begin=NSProcessInfo.processInfo.systemUptime;
    BOOL ok=st==noErr&&drain==noErr&&_encoded.status==noErr&&[self extract:first];
    _packMs=(NSProcessInfo.processInfo.systemUptime-begin)*1000;
    if(!ok)_error=[NSString stringWithFormat:@"encode/pack submit=%d drain=%d callback=%d",(int)st,(int)drain,(int)_encoded.status];
    if(_encoded.sample){CFRelease(_encoded.sample);_encoded.sample=NULL;}
    return ok;
}
@end

@interface ProbeController:UIViewController<MCSessionDelegate,MCBrowserViewControllerDelegate>
@property(nonatomic,strong) MCSession *session;
@property(nonatomic,strong) MCPeerID *peer;
@property(nonatomic,strong) MCPeerID *target;
@property(nonatomic,strong) UILabel *status;
@property(nonatomic,strong) UITextView *logView;
@property(nonatomic,strong) UIButton *pairButton,*startButton,*stopButton;
@property(nonatomic,strong) NSData *sps,*pps;
@property(nonatomic,strong) NSData *pendingAU;
@property(nonatomic,strong) LiveCodec *codec;
@property(nonatomic,strong) dispatch_queue_t codecQueue;
@property(nonatomic,strong) UILabel *shareIndicator,*demoLabel;
@property(nonatomic) BOOL encoding;
@property(nonatomic) double resizeSum,resizeMax,packSum;
@property(nonatomic) unsigned captureSeen,captureSlotDropped,vImageFrames,ciFrames,ackFrames;
@property(nonatomic) int targetFPS;
@property(nonatomic,strong) UISegmentedControl *fpsControl,*resizeControl;
@property(nonatomic) double sendSum,sendMax;
@property(nonatomic) BOOL preferVImage;
@property(nonatomic) NSUInteger captureGeneration;
@property(nonatomic) NSTimeInterval captureStart,firstAck;
@property(nonatomic) BOOL captureStarting,captureStopping;
@property(nonatomic) NSTimeInterval lastCapture,encodeSum,encodeMax;
@property(nonatomic) unsigned encodedCount,skippedBusy,ackedCount;
@property(nonatomic) BOOL slotBusy;
@property(nonatomic) BOOL active,browsing,awaiting;
@property(nonatomic) NSUInteger generation;
@property(nonatomic) uint32_t seq;
@property(nonatomic) NSTimeInterval started,sentAt,sumAck,maxAck;
@property(nonatomic) NSUInteger payloadBytes;
@end
@implementation ProbeController
- (UIButton *)button:(NSString*)title action:(SEL)action{
    UIButton *b=[UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *c=[UIButtonConfiguration filledButtonConfiguration];c.title=title;b.configuration=c;
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];[b.heightAnchor constraintGreaterThanOrEqualToConstant:44].active=YES;return b;
}
- (void)viewDidLoad{
    [super viewDidLoad];self.view.backgroundColor=UIColor.systemBackgroundColor;self.title=@"V9-L.2 Live Cast";
    UILabel *title=[UILabel new];title.text=@"TrollVNC V9-L.2 · Live Cast";title.font=[UIFont boldSystemFontOfSize:26];title.numberOfLines=0;
    UILabel *note=[UILabel new];note.text=@"Chia sẻ hình ảnh ứng dụng này qua ReplayKit sau khi anh cho phép. Không thu âm, không điều khiển, không chia sẻ ngoài ứng dụng. Dừng khi rời ứng dụng hoặc tối đa 60 giây.";note.numberOfLines=0;
    _status=[UILabel new];_status.numberOfLines=0;_status.text=@"Chưa ghép nối";
    _pairButton=[self button:@"Ghép nối Receiver" action:@selector(pair)];
    _startButton=[self button:@"Bắt đầu chia sẻ thử" action:@selector(startTransfer)];_startButton.enabled=NO;
    _stopButton=[self button:@"Dừng và ngắt kết nối" action:@selector(stop)];
    UIButton *export=[self button:@"Chia sẻ nhật ký" action:@selector(exportLog)];
    _logView=[UITextView new];_logView.editable=NO;_logView.font=[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];_logView.backgroundColor=UIColor.secondarySystemBackgroundColor;[_logView.heightAnchor constraintGreaterThanOrEqualToConstant:180].active=YES;
    _shareIndicator=[UILabel new];_shareIndicator.text=@"● CHƯA CHIA SẺ";_shareIndicator.textColor=UIColor.secondaryLabelColor;
    _demoLabel=[UILabel new];_demoLabel.text=@"Kéo thanh trượt để kiểm tra chuyển động";_demoLabel.textAlignment=NSTextAlignmentCenter;_demoLabel.numberOfLines=0;_demoLabel.backgroundColor=UIColor.systemTealColor;_demoLabel.textColor=UIColor.blackColor;[_demoLabel.heightAnchor constraintEqualToConstant:100].active=YES;
    UISlider *slider=[UISlider new];[slider addTarget:self action:@selector(moveDemo:) forControlEvents:UIControlEventValueChanged];
    _fpsControl=[[UISegmentedControl alloc]initWithItems:@[@"15 FPS",@"30 FPS"]];_fpsControl.selectedSegmentIndex=1;
    _resizeControl=[[UISegmentedControl alloc]initWithItems:@[@"CoreImage",@"vImage thử nghiệm"]];_resizeControl.selectedSegmentIndex=0;
    UIStackView *stack=[[UIStackView alloc]initWithArrangedSubviews:@[title,note,_shareIndicator,_status,_fpsControl,_resizeControl,_pairButton,_startButton,_stopButton,_demoLabel,slider,export,_logView]];
    stack.axis=UILayoutConstraintAxisVertical;stack.spacing=12;stack.translatesAutoresizingMaskIntoConstraints=NO;
    UIScrollView *scroll=[UIScrollView new];scroll.translatesAutoresizingMaskIntoConstraints=NO;[self.view addSubview:scroll];[scroll addSubview:stack];
    UILayoutGuide *safe=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[[scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],[scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],[scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],[scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],[stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16],[stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-16],[stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:16],[stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-16],[stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-32]]];
    [[NSNotificationCenter defaultCenter]addObserver:self selector:@selector(background:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    _codecQueue=dispatch_queue_create("vn.phai.v9live.codec",DISPATCH_QUEUE_SERIAL);
    [self line:@"V9L2 BEGIN foreground-app-only encryption=required worker=serial pool=3"];
}
- (void)line:(NSString*)s{
    NSString *line=[NSString stringWithFormat:@"%.3f %@\n",NSProcessInfo.processInfo.systemUptime,s];
    NSString *all=[(_logView.text?:@"") stringByAppendingString:line];
    _logView.text=all.length>24000?[all substringFromIndex:all.length-24000]:all;
    NSLog(@"%@",s);
}
- (void)moveDemo:(UISlider*)slider{
    _demoLabel.text=[NSString stringWithFormat:@"Kiểm tra chuyển động · %d%%",(int)(slider.value*100)];
    _demoLabel.backgroundColor=[UIColor colorWithHue:slider.value saturation:.8 brightness:.9 alpha:1];
}
- (void)processFrame:(CVPixelBufferRef)source generation:(NSUInteger)gen{
    if(gen!=_generation||!_active||_captureStarting||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    NSTimeInterval now=NSProcessInfo.processInfo.systemUptime;
    if(_encoding||_awaiting||_pendingAU||(_lastCapture&&now-_lastCapture<1.0/_targetFPS-.001)){_skippedBusy++;return;}
    _lastCapture=now;
    LiveCodec *codec=_codec;if(!codec)return;
    BOOL first=_seq==0;CMTime pts=CMTimeMakeWithSeconds(now-_captureStart,1000000);
    _encoding=YES;
    CVPixelBufferRetain(source);
    dispatch_async(_codecQueue,^{
        @autoreleasepool{
            BOOL ok=[codec encode:source pts:pts first:first];CVPixelBufferRelease(source);
            NSData *au=codec.au,*sps=codec.sps,*pps=codec.pps;
            double resize=codec.resizeMs,encode=codec.encodeMs,pack=codec.packMs;BOOL usedVImage=codec.usedVImage;
            NSString *error=codec.error;
            dispatch_async(dispatch_get_main_queue(),^{
                if(gen!=self.generation||!self.active)return;
                self.encoding=NO;
                if(UIApplication.sharedApplication.applicationState!=UIApplicationStateActive){[self reset:@"not-active"];return;}
                if(!ok){[self line:error?:@"codec-failed"];[self reset:@"encode-failed"];return;}
                self.sps=sps;self.pps=pps;self.pendingAU=au;
                self.encodedCount++;self.encodeSum+=encode;self.encodeMax=MAX(self.encodeMax,encode);
                self.resizeSum+=resize;self.resizeMax=MAX(self.resizeMax,resize);self.packSum+=pack;if(usedVImage)self.vImageFrames++;else self.ciFrames++;
                if(self.encodedCount==1||self.encodedCount%60==0)[self line:[NSString stringWithFormat:@"stage frame=%u resizeMs=%.2f encodeMs=%.2f packMs=%.2f resizePath=%@",self.encodedCount,resize,encode,pack,usedVImage?@"vImage":@"CI"]];
                [self sendNext];
            });
        }
    });
}
- (void)stopRecorder{
    if(_captureStarting||_captureStopping)return;
    RPScreenRecorder *rec=RPScreenRecorder.sharedRecorder;
    if(!rec.recording){_pairButton.enabled=YES;return;}
    _captureStopping=YES;_pairButton.enabled=NO;
    [rec stopCaptureWithHandler:^(NSError *error){
        dispatch_async(dispatch_get_main_queue(),^{self.captureStopping=NO;self.pairButton.enabled=YES;[self line:[NSString stringWithFormat:@"capture stop %@",error.localizedDescription?:@"OK"]];});
    }];
}
- (void)pair{
    [self reset:@"new-pair"];
    if(_captureStarting||_captureStopping)return;
    NSString *name=[@"V9-L2-" stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:6]];
    _peer=[[MCPeerID alloc]initWithDisplayName:name];
    _session=[[MCSession alloc]initWithPeer:_peer securityIdentity:nil encryptionPreference:MCEncryptionRequired];
    _session.delegate=self;
    _browsing=YES;
    MCBrowserViewController *browser=[[MCBrowserViewController alloc]initWithServiceType:Service session:_session];
    browser.minimumNumberOfPeers=2;browser.maximumNumberOfPeers=2;browser.delegate=self;
    [self presentViewController:browser animated:YES completion:nil];
    [self line:@"pair browser-open"];
}
- (void)browserViewControllerDidFinish:(MCBrowserViewController*)b{
    _browsing=NO;
    NSArray *peers=_session.connectedPeers;
    _target=peers.count==1?peers.firstObject:nil;
    _startButton.enabled=_target!=nil;
    _status.text=_target?@"Đã ghép nối · nhấn Bắt đầu":@"Chưa có đúng một Receiver";
    [b dismissViewControllerAnimated:YES completion:nil];
}
- (void)browserViewControllerWasCancelled:(MCBrowserViewController*)b{
    [b dismissViewControllerAnimated:YES completion:nil];[self reset:@"pair-cancel"];
}
- (void)reset:(NSString*)reason{
    BOOL wasActive=_active;
    _generation++;_active=NO;_awaiting=NO;_browsing=NO;_startButton.enabled=NO;_pairButton.enabled=!_captureStarting&&!_captureStopping;
    _shareIndicator.text=@"● ĐÃ DỪNG CHIA SẺ";_shareIndicator.textColor=UIColor.secondaryLabelColor;
    unsigned seen=0,slotDrops=0;
    @synchronized(self){seen=_captureSeen;slotDrops=_captureSlotDropped;_captureGeneration=0;}
    if(wasActive)[self line:[NSString stringWithFormat:@"LIVE summary encoded=%u acked=%u captureSeen=%u captureSlotDropped=%u skippedBeforeEncode=%u avgResizeMs=%.2f maxResizeMs=%.2f avgEncodeMs=%.2f maxEncodeMs=%.2f avgPackMs=%.2f",_encodedCount,_ackedCount,seen,slotDrops,_skippedBusy,_encodedCount?_resizeSum/_encodedCount:0,_resizeMax,_encodedCount?_encodeSum/_encodedCount:0,_encodeMax,_encodedCount?_packSum/_encodedCount:0]];
    if(wasActive)[self line:[NSString stringWithFormat:@"PROFILE targetFPS=%d vImageFrames=%u ciFrames=%u ackFrames=%u avgSendCallMs=%.2f maxSendCallMs=%.2f",_targetFPS,_vImageFrames,_ciFrames,_ackFrames,_ackFrames?_sendSum/_ackFrames:0,_sendMax]];
    _fpsControl.enabled=YES;_resizeControl.enabled=YES;
    _pendingAU=nil;_sps=nil;_pps=nil;_encoding=NO;_codec=nil;[self stopRecorder];
    MCSession *old=_session;_session=nil;_target=nil;old.delegate=nil;[old disconnect];
    _status.text=[@"Đã dừng · " stringByAppendingString:reason];[self line:[@"stop " stringByAppendingString:reason]];
}
- (void)stop{[self reset:@"user"];}
- (void)background:(NSNotification*)n{[self reset:@"background"];}
- (void)startTransfer{
    if(_active||_captureStarting||_captureStopping||_browsing||!_target||_session.connectedPeers.count!=1||![_session.connectedPeers containsObject:_target]||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    RPScreenRecorder *rec=RPScreenRecorder.sharedRecorder;
    if(!rec.available||rec.recording){[self reset:@"replaykit-unavailable"];return;}
    _active=YES;_awaiting=NO;_generation++;_seq=0;_started=NSProcessInfo.processInfo.systemUptime;_sumAck=0;_maxAck=0;_payloadBytes=0;_encodedCount=0;_skippedBusy=0;_ackedCount=0;_encodeSum=0;_encodeMax=0;_lastCapture=0;_encoding=NO;_resizeSum=0;_resizeMax=0;_packSum=0;_firstAck=0;_captureStart=0;
    _startButton.enabled=NO;_pairButton.enabled=NO;_status.text=@"Đang yêu cầu ReplayKit…";
    _targetFPS=_fpsControl.selectedSegmentIndex==0?15:30;
    _preferVImage=_resizeControl.selectedSegmentIndex==1;
    _vImageFrames=0;_ciFrames=0;_ackFrames=0;_sendSum=0;_sendMax=0;
    _fpsControl.enabled=NO;_resizeControl.enabled=NO;
    _codec=[LiveCodec new];_codec.targetFPS=_targetFPS;_codec.preferVImage=_preferVImage;
    if(![_codec prepare]){[self line:_codec.error?:@"encoder-setup"];[self reset:@"encoder-setup"];return;}
    [self line:@"encoder prepared hardwareActive=unknown pool=3"];
    rec.microphoneEnabled=NO;rec.cameraEnabled=NO;
    NSUInteger gen=_generation;
    @synchronized(self){_captureGeneration=gen;_captureSeen=0;_captureSlotDropped=0;}
    _captureStarting=YES;
    __weak typeof(self) weak=self;
    [rec startCaptureWithHandler:^(CMSampleBufferRef sample,RPSampleBufferType type,NSError *error){
        ProbeController *me=weak;if(!me)return;
        if(error){dispatch_async(dispatch_get_main_queue(),^{if(me.generation==gen)[me reset:@"capture-error"];});return;}
        if(type!=RPSampleBufferTypeVideo||!sample||!CMSampleBufferDataIsReady(sample))return;
        CVPixelBufferRef pb=CMSampleBufferGetImageBuffer(sample);if(!pb)return;
        @synchronized(me){if(me.captureGeneration!=gen)return;me.captureSeen++;if(me.slotBusy){me.captureSlotDropped++;return;}me.slotBusy=YES;}
        CVPixelBufferRetain(pb);
        dispatch_async(dispatch_get_main_queue(),^{[me processFrame:pb generation:gen];CVPixelBufferRelease(pb);@synchronized(me){me.slotBusy=NO;}});
    } completionHandler:^(NSError *error){
        dispatch_async(dispatch_get_main_queue(),^{
            self.captureStarting=NO;
            if(self.generation!=gen){[self stopRecorder];return;}
            if(error){[self line:[NSString stringWithFormat:@"capture start error=%@",error.localizedDescription]];[self reset:@"capture-denied-or-failed"];return;}
            self.captureStart=NSProcessInfo.processInfo.systemUptime;
            self.shareIndicator.text=@"● ĐANG CHIA SẺ ỨNG DỤNG";self.shareIndicator.textColor=UIColor.systemRedColor;
            self.status.text=@"Đang phát · kéo thanh trượt để thử";
            [self line:@"capture started user-approved audio=0"];
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW,60*NSEC_PER_SEC),dispatch_get_main_queue(),^{if(self.active&&self.generation==gen)[self reset:@"time-limit"];});
        });
    }];
}
- (void)sendNext{
    if(!_active||_awaiting||_seq>600||!_pendingAU||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    NSMutableData *msg=[NSMutableData data];
    if(_seq==0){
        [msg appendBytes:"TV9C" length:4];put32(msg,0);put32(msg,628);put32(msg,1116);put32(msg,(uint32_t)_targetFPS);put32(msg,600);putField(msg,_sps);putField(msg,_pps);
    }else{
        NSData *au=_pendingAU;[msg appendBytes:"TV9F" length:4];put32(msg,_seq);putField(msg,au);
    }
    NSError *error=nil;
    _sentAt=NSProcessInfo.processInfo.systemUptime;_awaiting=YES;
    if(![_session sendData:msg toPeers:@[_target] withMode:MCSessionSendDataReliable error:&error]){
        [self line:[NSString stringWithFormat:@"send error=%@",error.localizedDescription?:@"unknown"]];[self reset:@"send-failed"];return;
    }
    if(_seq>0){double callMs=(NSProcessInfo.processInfo.systemUptime-_sentAt)*1000;_sendSum+=callMs;_sendMax=MAX(_sendMax,callMs);_ackFrames++;}
    _payloadBytes+=msg.length;
    NSUInteger gen=_generation;uint32_t seq=_seq;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC),dispatch_get_main_queue(),^{
        if(self.active&&self.generation==gen&&self.awaiting&&self.seq==seq){[self line:[NSString stringWithFormat:@"ACK timeout seq=%u",seq]];[self reset:@"ack-timeout"];}
    });
}
- (void)acceptAck:(NSData*)d peer:(MCPeerID*)p session:(MCSession*)session{
    if(session!=_session||!_active||!_awaiting||![_target isEqual:p]||d.length!=8||memcmp(d.bytes,"TV9A",4))return;
    NSUInteger offset=4;uint32_t seq=0;if(!get32(d,&offset,&seq)||seq!=_seq)return;
    _awaiting=NO;if(seq>0)_pendingAU=nil;double ms=(NSProcessInfo.processInfo.systemUptime-_sentAt)*1000;
    if(seq>0){_ackedCount++;_sumAck+=ms;_maxAck=MAX(_maxAck,ms);if(seq==1)_firstAck=NSProcessInfo.processInfo.systemUptime;
        if(seq==1||seq%30==0)_status.text=[NSString stringWithFormat:@"Đang phát · %u/600 · %.1f FPS",seq,seq>1?(seq-1)/MAX(NSProcessInfo.processInfo.systemUptime-_firstAck,.001):0.0];
    }
    if(seq==0||seq==1||seq%30==0)[self line:[NSString stringWithFormat:@"ack seq=%u elapsedMs=%.2f",seq,ms]];
    if(seq==600){
        double elapsed=NSProcessInfo.processInfo.systemUptime-_started;
        NSString *summary=[NSString stringWithFormat:@"SUMMARY acked=600 elapsed=%.3fs fps=%.2f steadyFPS=%.2f ackAvgMs=%.2f ackMaxMs=%.2f appBytes=%lu",elapsed,600/MAX(elapsed,.001),599/MAX(NSProcessInfo.processInfo.systemUptime-_firstAck,.001),_sumAck/600,_maxAck,(unsigned long)_payloadBytes];
        [self line:summary];[self reset:@"complete"];_status.text=@"PASS live · 600/600 ACK";return;
    }
    _seq++;
    NSUInteger gen=_generation;
    // Config ACK releases the first IDR. Later ACKs allow the next capture.
    if(seq==0&&_generation==gen)[self sendNext];
}
- (void)session:(MCSession*)session peer:(MCPeerID*)peer didChangeState:(MCSessionState)state{
    dispatch_async(dispatch_get_main_queue(),^{
        if(session!=self.session)return;
        [self line:[NSString stringWithFormat:@"peer state=%ld",(long)state]];
        if(state==MCSessionStateNotConnected&&[peer isEqual:self.target])[self reset:@"peer-disconnected"];
        if(session.connectedPeers.count>1)[self reset:@"extra-peer"];
    });
}
- (void)session:(MCSession*)session didReceiveData:(NSData*)data fromPeer:(MCPeerID*)peer{
    if(data.length!=8)return;
    dispatch_async(dispatch_get_main_queue(),^{[self acceptAck:data peer:peer session:session];});
}
- (void)session:(MCSession*)s didReceiveStream:(NSInputStream*)stream withName:(NSString*)name fromPeer:(MCPeerID*)peer{[stream close];}
- (void)session:(MCSession*)s didStartReceivingResourceWithName:(NSString*)name fromPeer:(MCPeerID*)peer withProgress:(NSProgress*)progress{[progress cancel];}
- (void)session:(MCSession*)s didFinishReceivingResourceWithName:(NSString*)name fromPeer:(MCPeerID*)peer atURL:(NSURL*)url withError:(NSError*)error{}
- (void)exportLog{
    UIActivityViewController *share=[[UIActivityViewController alloc]initWithActivityItems:@[_logView.text?:@""] applicationActivities:nil];
    if(share.popoverPresentationController){share.popoverPresentationController.sourceView=self.view;share.popoverPresentationController.sourceRect=self.view.bounds;}
    [self presentViewController:share animated:YES completion:nil];
}
@end
@interface AppDelegate:UIResponder<UIApplicationDelegate>
@property(nonatomic,strong) UIWindow *window;
@end
@implementation AppDelegate
- (BOOL)application:(UIApplication*)app didFinishLaunchingWithOptions:(NSDictionary*)opts{
    _window=[[UIWindow alloc]initWithFrame:UIScreen.mainScreen.bounds];_window.rootViewController=[ProbeController new];[_window makeKeyAndVisible];return YES;
}
@end
int main(int argc,char **argv){@autoreleasepool{return UIApplicationMain(argc,argv,nil,NSStringFromClass(AppDelegate.class));}}
