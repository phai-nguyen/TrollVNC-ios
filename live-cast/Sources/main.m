// SPDX-License-Identifier: GPL-2.0-only
#import <UIKit/UIKit.h>
#import <MultipeerConnectivity/MultipeerConnectivity.h>
#import <ReplayKit/ReplayKit.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreImage/CoreImage.h>
#include <string.h>
#include <stdint.h>

static NSString *const Service=@"tvnc-v9-live";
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
@interface ProbeController:UIViewController<MCSessionDelegate,MCBrowserViewControllerDelegate>
@property(nonatomic,strong) MCSession *session;
@property(nonatomic,strong) MCPeerID *peer;
@property(nonatomic,strong) MCPeerID *target;
@property(nonatomic,strong) UILabel *status;
@property(nonatomic,strong) UITextView *logView;
@property(nonatomic,strong) UIButton *pairButton,*startButton,*stopButton;
@property(nonatomic,strong) NSData *sps,*pps;
@property(nonatomic,strong) NSData *pendingAU;
@property(nonatomic,strong) CIContext *ci;
@property(nonatomic,strong) UILabel *shareIndicator,*demoLabel;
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
@implementation ProbeController {
    VTCompressionSessionRef _encoder;
    LiveOutput _encoded;
    CGColorSpaceRef _colorSpace;
}
- (UIButton *)button:(NSString*)title action:(SEL)action{
    UIButton *b=[UIButton buttonWithType:UIButtonTypeSystem];
    UIButtonConfiguration *c=[UIButtonConfiguration filledButtonConfiguration];c.title=title;b.configuration=c;
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];[b.heightAnchor constraintGreaterThanOrEqualToConstant:44].active=YES;return b;
}
- (void)viewDidLoad{
    [super viewDidLoad];self.view.backgroundColor=UIColor.systemBackgroundColor;self.title=@"V9-L Live Cast";
    UILabel *title=[UILabel new];title.text=@"TrollVNC V9-L · Live Cast";title.font=[UIFont boldSystemFontOfSize:26];title.numberOfLines=0;
    UILabel *note=[UILabel new];note.text=@"Chia sẻ hình ảnh ứng dụng này qua ReplayKit sau khi anh cho phép. Không thu âm, không điều khiển, không chia sẻ ngoài ứng dụng. Dừng khi rời ứng dụng hoặc tối đa 30 giây.";note.numberOfLines=0;
    _status=[UILabel new];_status.numberOfLines=0;_status.text=@"Chưa ghép nối";
    _pairButton=[self button:@"Ghép nối Receiver" action:@selector(pair)];
    _startButton=[self button:@"Bắt đầu chia sẻ thử" action:@selector(startTransfer)];_startButton.enabled=NO;
    _stopButton=[self button:@"Dừng và ngắt kết nối" action:@selector(stop)];
    UIButton *export=[self button:@"Chia sẻ nhật ký" action:@selector(exportLog)];
    _logView=[UITextView new];_logView.editable=NO;_logView.font=[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];_logView.backgroundColor=UIColor.secondarySystemBackgroundColor;[_logView.heightAnchor constraintGreaterThanOrEqualToConstant:180].active=YES;
    _shareIndicator=[UILabel new];_shareIndicator.text=@"● CHƯA CHIA SẺ";_shareIndicator.textColor=UIColor.secondaryLabelColor;
    _demoLabel=[UILabel new];_demoLabel.text=@"Kéo thanh trượt để kiểm tra chuyển động";_demoLabel.textAlignment=NSTextAlignmentCenter;_demoLabel.numberOfLines=0;_demoLabel.backgroundColor=UIColor.systemTealColor;_demoLabel.textColor=UIColor.blackColor;[_demoLabel.heightAnchor constraintEqualToConstant:100].active=YES;
    UISlider *slider=[UISlider new];[slider addTarget:self action:@selector(moveDemo:) forControlEvents:UIControlEventValueChanged];
    UIStackView *stack=[[UIStackView alloc]initWithArrangedSubviews:@[title,note,_shareIndicator,_status,_pairButton,_startButton,_stopButton,_demoLabel,slider,export,_logView]];
    stack.axis=UILayoutConstraintAxisVertical;stack.spacing=12;stack.translatesAutoresizingMaskIntoConstraints=NO;
    UIScrollView *scroll=[UIScrollView new];scroll.translatesAutoresizingMaskIntoConstraints=NO;[self.view addSubview:scroll];[scroll addSubview:stack];
    UILayoutGuide *safe=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[[scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],[scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],[scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],[scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],[stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16],[stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-16],[stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:16],[stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-16],[stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-32]]];
    [[NSNotificationCenter defaultCenter]addObserver:self selector:@selector(background:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    [self line:@"V9L BEGIN foreground-app-only encryption=required"];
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
- (void)releaseEncoder{
    if(_encoder){VTCompressionSessionInvalidate(_encoder);CFRelease(_encoder);_encoder=NULL;}
    if(_encoded.sample){CFRelease(_encoded.sample);_encoded.sample=NULL;}
    if(_colorSpace){CGColorSpaceRelease(_colorSpace);_colorSpace=NULL;}
    _ci=nil;
}
- (BOOL)setupEncoder{
    NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),(__bridge NSString*)kCVPixelBufferWidthKey:@628,(__bridge NSString*)kCVPixelBufferHeightKey:@1116,(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    OSStatus st=VTCompressionSessionCreate(kCFAllocatorDefault,628,1116,kCMVideoCodecType_H264,NULL,(__bridge CFDictionaryRef)attrs,NULL,encoded,&_encoded,&_encoder);
    [self line:[NSString stringWithFormat:@"encoder create=%d hardwareActive=unknown",(int)st]];
    if(st!=noErr||!_encoder)return NO;
    NSDictionary *props=@{(__bridge NSString*)kVTCompressionPropertyKey_RealTime:@YES,(__bridge NSString*)kVTCompressionPropertyKey_AllowFrameReordering:@NO,(__bridge NSString*)kVTCompressionPropertyKey_ProfileLevel:(__bridge NSString*)kVTProfileLevel_H264_Baseline_AutoLevel,(__bridge NSString*)kVTCompressionPropertyKey_AverageBitRate:@3000000,(__bridge NSString*)kVTCompressionPropertyKey_ExpectedFrameRate:@30,(__bridge NSString*)kVTCompressionPropertyKey_MaxKeyFrameInterval:@30,(__bridge NSString*)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration:@1};
    for(NSString *key in props){
        st=VTSessionSetProperty(_encoder,(__bridge CFStringRef)key,(__bridge CFTypeRef)props[key]);
        [self line:[NSString stringWithFormat:@"encoder property %@=%d",key,(int)st]];
        if(st!=noErr)return NO;
    }
    st=VTCompressionSessionPrepareToEncodeFrames(_encoder);
    _ci=[CIContext contextWithOptions:nil];_colorSpace=CGColorSpaceCreateDeviceRGB();
    return st==noErr&&_ci&&_colorSpace;
}
- (BOOL)extractOutput{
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
    if(!validAU(au,_seq==0))return NO;
    _pendingAU=au;return YES;
}
- (void)processFrame:(CVPixelBufferRef)source generation:(NSUInteger)gen{
    if(gen!=_generation||!_active||_captureStarting||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    NSTimeInterval now=NSProcessInfo.processInfo.systemUptime;
    if(_awaiting||_pendingAU||(_lastCapture&&now-_lastCapture<1.0/30)){_skippedBusy++;return;}
    _lastCapture=now;
    size_t sw=CVPixelBufferGetWidth(source),sh=CVPixelBufferGetHeight(source);
    if(!sw||!sh||sw>sh){[self reset:@"portrait-required"];return;}
    CVPixelBufferRef pb=NULL;
    NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    if(CVPixelBufferCreate(kCFAllocatorDefault,628,1116,kCVPixelFormatType_32BGRA,(__bridge CFDictionaryRef)attrs,&pb)!=kCVReturnSuccess||!pb){if(pb)CFRelease(pb);[self reset:@"pixel-buffer"];return;}
    CIImage *image=[CIImage imageWithCVPixelBuffer:source];
    CGRect rect=CGRectMake(0,0,628,1116);
    CGFloat scale=MIN(628.0/sw,1116.0/sh);
    image=[image imageByApplyingTransform:CGAffineTransformMakeScale(scale,scale)];
    CGRect e=image.extent;
    image=[image imageByApplyingTransform:CGAffineTransformMakeTranslation((628-e.size.width)/2-e.origin.x,(1116-e.size.height)/2-e.origin.y)];
    CIImage *black=[[CIImage imageWithColor:[CIColor colorWithRed:0 green:0 blue:0 alpha:1]] imageByCroppingToRect:rect];
    [_ci render:[[image imageByCompositingOverImage:black] imageByCroppingToRect:rect] toCVPixelBuffer:pb bounds:rect colorSpace:_colorSpace];
    if(_encoded.sample){CFRelease(_encoded.sample);_encoded.sample=NULL;}_encoded.status=noErr;
    NSTimeInterval begin=NSProcessInfo.processInfo.systemUptime;
    VTEncodeInfoFlags flags=0;
    NSDictionary *opts=_seq==0?@{(__bridge NSString*)kVTEncodeFrameOptionKey_ForceKeyFrame:@YES}:nil;
    OSStatus st=VTCompressionSessionEncodeFrame(_encoder,pb,CMTimeMakeWithSeconds(now-_started,1000000),CMTimeMake(1,30),(__bridge CFDictionaryRef)opts,NULL,&flags);
    OSStatus drain=st==noErr?VTCompressionSessionCompleteFrames(_encoder,kCMTimeInvalid):st;
    CVPixelBufferRelease(pb);
    double ms=(NSProcessInfo.processInfo.systemUptime-begin)*1000;
    if(st!=noErr||drain!=noErr||_encoded.status!=noErr||![self extractOutput]){
        [self line:[NSString stringWithFormat:@"encode fail submit=%d drain=%d callback=%d",(int)st,(int)drain,(int)_encoded.status]];[self reset:@"encode-failed"];return;
    }
    if(_encoded.sample){CFRelease(_encoded.sample);_encoded.sample=NULL;}
    _encodedCount++;_encodeSum+=ms;_encodeMax=MAX(_encodeMax,ms);
    [self sendNext];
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
    NSString *name=[@"V9-Live-" stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:6]];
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
    if(wasActive)[self line:[NSString stringWithFormat:@"LIVE summary encoded=%u acked=%u skippedBeforeEncode=%u avgEncodeMs=%.2f maxEncodeMs=%.2f",_encodedCount,_ackedCount,_skippedBusy,_encodedCount?_encodeSum/_encodedCount:0,_encodeMax]];
    _pendingAU=nil;_sps=nil;_pps=nil;[self releaseEncoder];[self stopRecorder];
    MCSession *old=_session;_session=nil;_target=nil;old.delegate=nil;[old disconnect];
    _status.text=[@"Đã dừng · " stringByAppendingString:reason];[self line:[@"stop " stringByAppendingString:reason]];
}
- (void)stop{[self reset:@"user"];}
- (void)background:(NSNotification*)n{[self reset:@"background"];}
- (void)startTransfer{
    if(_active||_captureStarting||_captureStopping||_browsing||!_target||_session.connectedPeers.count!=1||![_session.connectedPeers containsObject:_target]||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    RPScreenRecorder *rec=RPScreenRecorder.sharedRecorder;
    if(!rec.available||rec.recording){[self reset:@"replaykit-unavailable"];return;}
    _active=YES;_awaiting=NO;_generation++;_seq=0;_started=NSProcessInfo.processInfo.systemUptime;_sumAck=0;_maxAck=0;_payloadBytes=0;_encodedCount=0;_skippedBusy=0;_ackedCount=0;_encodeSum=0;_encodeMax=0;_lastCapture=0;
    _startButton.enabled=NO;_pairButton.enabled=NO;_status.text=@"Đang yêu cầu ReplayKit…";
    if(![self setupEncoder]){[self reset:@"encoder-setup"];return;}
    rec.microphoneEnabled=NO;rec.cameraEnabled=NO;
    NSUInteger gen=_generation;
    _captureStarting=YES;
    __weak typeof(self) weak=self;
    [rec startCaptureWithHandler:^(CMSampleBufferRef sample,RPSampleBufferType type,NSError *error){
        ProbeController *me=weak;if(!me)return;
        if(error){dispatch_async(dispatch_get_main_queue(),^{if(me.generation==gen)[me reset:@"capture-error"];});return;}
        if(type!=RPSampleBufferTypeVideo||!sample||!CMSampleBufferDataIsReady(sample))return;
        CVPixelBufferRef pb=CMSampleBufferGetImageBuffer(sample);if(!pb)return;
        @synchronized(me){if(me.slotBusy)return;me.slotBusy=YES;}
        CVPixelBufferRetain(pb);
        dispatch_async(dispatch_get_main_queue(),^{[me processFrame:pb generation:gen];CVPixelBufferRelease(pb);@synchronized(me){me.slotBusy=NO;}});
    } completionHandler:^(NSError *error){
        dispatch_async(dispatch_get_main_queue(),^{
            self.captureStarting=NO;
            if(self.generation!=gen){[self stopRecorder];return;}
            if(error){[self line:[NSString stringWithFormat:@"capture start error=%@",error.localizedDescription]];[self reset:@"capture-denied-or-failed"];return;}
            self.shareIndicator.text=@"● ĐANG CHIA SẺ ỨNG DỤNG";self.shareIndicator.textColor=UIColor.systemRedColor;
            self.status.text=@"Đang phát · kéo thanh trượt để thử";
            [self line:@"capture started user-approved audio=0"];
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW,30*NSEC_PER_SEC),dispatch_get_main_queue(),^{if(self.active&&self.generation==gen)[self reset:@"time-limit"];});
        });
    }];
}
- (void)sendNext{
    if(!_active||_awaiting||_seq>300||!_pendingAU||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    NSMutableData *msg=[NSMutableData data];
    if(_seq==0){
        [msg appendBytes:"TV9C" length:4];put32(msg,0);put32(msg,628);put32(msg,1116);put32(msg,30);put32(msg,300);putField(msg,_sps);putField(msg,_pps);
    }else{
        NSData *au=_pendingAU;[msg appendBytes:"TV9F" length:4];put32(msg,_seq);putField(msg,au);
    }
    NSError *error=nil;
    _sentAt=NSProcessInfo.processInfo.systemUptime;_awaiting=YES;
    if(![_session sendData:msg toPeers:@[_target] withMode:MCSessionSendDataReliable error:&error]){
        [self line:[NSString stringWithFormat:@"send error=%@",error.localizedDescription?:@"unknown"]];[self reset:@"send-failed"];return;
    }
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
    if(seq>0){_ackedCount++;_sumAck+=ms;_maxAck=MAX(_maxAck,ms);}
    if(seq==0||seq==1||seq%30==0)[self line:[NSString stringWithFormat:@"ack seq=%u elapsedMs=%.2f",seq,ms]];
    if(seq==300){
        double elapsed=NSProcessInfo.processInfo.systemUptime-_started;
        NSString *summary=[NSString stringWithFormat:@"SUMMARY acked=300 elapsed=%.3fs fps=%.2f ackAvgMs=%.2f ackMaxMs=%.2f appBytes=%lu",elapsed,300/MAX(elapsed,.001),_sumAck/300,_maxAck,(unsigned long)_payloadBytes];
        [self line:summary];[self reset:@"complete"];_status.text=@"PASS live · 300/300 ACK";return;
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
