// SPDX-License-Identifier: GPL-2.0-only
// Included once in the main app. Synthetic codec diagnostics only, no screen/network/input.
#import <VideoToolbox/VideoToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <stdint.h>
#import <math.h>
#import "TV101Offline.inc"
#import "TV102SampleServer.inc"
#import "TV105Live.inc"
typedef struct { unsigned count,failed; uint64_t bytes; BOOL firstIDR,sets; } TV10Stats;
static void tv10Output(void *ref,void *frame,OSStatus status,VTEncodeInfoFlags flags,CMSampleBufferRef sample){
    TV10Stats *s=ref;
    if(status!=noErr||!sample||(flags&kVTEncodeInfo_FrameDropped)||!CMSampleBufferDataIsReady(sample)){s->failed++;return;}
    CMBlockBufferRef b=CMSampleBufferGetDataBuffer(sample);
    size_t n=b?CMBlockBufferGetDataLength(b):0;
    if(!n||n>2*1024*1024){s->failed++;return;}
    if(!s->count){
        CMFormatDescriptionRef f=CMSampleBufferGetFormatDescription(sample);size_t count=0;int header=0;
        BOOL sps=NO,pps=NO;
        if(f&&CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f,0,NULL,NULL,&count,&header)==noErr&&header==4&&count<=32){
            for(size_t i=0;i<count;i++){const uint8_t *q=NULL;size_t len=0;
                if(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f,i,&q,&len,NULL,NULL)==noErr&&q&&len){sps|=(q[0]&31)==7;pps|=(q[0]&31)==8;}}
        }
        s->sets=sps&&pps;
        CFArrayRef attachments=CMSampleBufferGetSampleAttachmentsArray(sample,false);
        s->firstIDR=(!attachments||!CFArrayGetCount(attachments)||!CFDictionaryContainsKey((CFDictionaryRef)CFArrayGetValueAtIndex(attachments,0),kCMSampleAttachmentKey_NotSync));
    }
    s->count++;s->bytes+=n;
}
@interface TV10CodecLab : UIViewController
@property(nonatomic,strong) UITextView *output;
@property(nonatomic,strong) UIButton *runButton,*fixtureButton;
@property(atomic) BOOL cancelled;
@property(nonatomic) BOOL running;
@end
@implementation TV10CodecLab
- (UIButton*)button:(NSString*)title sel:(SEL)sel{
    UIButton *b=[UIButton buttonWithType:UIButtonTypeSystem];[b setTitle:title forState:UIControlStateNormal];[b addTarget:self action:sel forControlEvents:UIControlEventTouchUpInside];[b.heightAnchor constraintGreaterThanOrEqualToConstant:44].active=YES;return b;
}
- (void)viewDidLoad{
    [super viewDidLoad];self.title=@"V10.5 · Kiểm thử video";self.view.backgroundColor=UIColor.systemBackgroundColor;
    UILabel *note=[UILabel new];note.numberOfLines=0;note.text=@"Kiểm thử nội bộ: 120 khung màu tổng hợp, 628 × 1116. So sánh kích thước BGRA thô và H.264; không phải RFB thực. Không capture màn hình hoặc truyền mạng.";
    _runButton=[self button:@"Mã hóa H.264 + BGRA tổng hợp" sel:@selector(run)];
    _fixtureButton=[self button:@"Open H.264 50 · mẫu chung" sel:@selector(runFixture)];
    UIButton *transport=[self button:@"Phát mẫu H.264 qua RFB" sel:@selector(openSampleServer)];
    UIButton *live=[self button:@"Chia sẻ trực tiếp TLS" sel:@selector(openLiveServer)];
    UIButton *stop=[self button:@"Dừng kiểm thử" sel:@selector(cancel)];
    UIButton *export=[self button:@"Xuất nhật ký TXT" sel:@selector(exportLog)];
    _output=[UITextView new];_output.editable=NO;_output.font=[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];_output.backgroundColor=UIColor.secondarySystemBackgroundColor;_output.text=@"V10.1 codec lab · offline\n";
    UIStackView *stack=[[UIStackView alloc]initWithArrangedSubviews:@[note,_runButton,_fixtureButton,transport,live,stop,export,_output]];stack.axis=UILayoutConstraintAxisVertical;stack.spacing=8;stack.translatesAutoresizingMaskIntoConstraints=NO;[self.view addSubview:stack];
    UILayoutGuide *g=self.view.safeAreaLayoutGuide;[NSLayoutConstraint activateConstraints:@[[stack.topAnchor constraintEqualToAnchor:g.topAnchor constant:12],[stack.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-12],[stack.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:12],[stack.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-12]]];
    [[NSNotificationCenter defaultCenter]addObserver:self selector:@selector(cancel) name:UIApplicationWillResignActiveNotification object:nil];
}
- (void)dealloc{[[NSNotificationCenter defaultCenter]removeObserver:self];}
- (void)viewWillDisappear:(BOOL)animated{[super viewWillDisappear:animated];[self cancel];}
- (void)cancel{self.cancelled=YES;}
- (void)line:(NSString*)s{_output.text=[_output.text stringByAppendingFormat:@"%@\n",s];NSLog(@"V10 LAB %@",s);}
- (void)exportLog{
    if(_running)return;
    NSURL *url=[NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:@"TrollVNC-V10.1-Codec.txt"]];
    NSError *error=nil;if(![_output.text writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:&error]){[self line:@"Không thể tạo TXT"];return;}
    UIActivityViewController *v=[[UIActivityViewController alloc]initWithActivityItems:@[url] applicationActivities:nil];v.popoverPresentationController.sourceView=self.view;v.popoverPresentationController.sourceRect=self.view.bounds;[self presentViewController:v animated:YES completion:nil];
}
- (void)openLiveServer {
    if(!_running)[self.navigationController pushViewController:[TV105LiveServer new] animated:YES];
}
- (void)openSampleServer {
    if(!_running)[self.navigationController pushViewController:[TV102SampleServer new] animated:YES];
}
- (void)runFixture{
    if(_running)return;_running=YES;self.cancelled=NO;_runButton.enabled=NO;_fixtureButton.enabled=NO;
    _output.text=@"";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool{
            NSString *summary=nil;
            TV101RunFixture(@"A11",^(NSString *line){dispatch_async(dispatch_get_main_queue(),^{[self line:line];});},^BOOL{return self.cancelled;},NULL,&summary);
            dispatch_async(dispatch_get_main_queue(),^{self.running=NO;self.runButton.enabled=YES;self.fixtureButton.enabled=YES;});
        }
    });
}
- (void)run{
    if(_running)return;_running=YES;self.cancelled=NO;_runButton.enabled=NO;_fixtureButton.enabled=NO;
    _output.text=@"";[self line:[NSString stringWithFormat:@"V10.1 LAB caseID=TVNC-ENC-BGRA-001 runID=%@ role=A11 synthetic-only 120 frames 628x1116 targetFPS=30",NSUUID.UUID.UUIDString]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool{
            const int W=628,H=1116,N=120;
            TV10Stats stats={0};VTCompressionSessionRef enc=NULL;CVPixelBufferRef pb=NULL;
            NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),(__bridge NSString*)kCVPixelBufferWidthKey:@(W),(__bridge NSString*)kCVPixelBufferHeightKey:@(H),(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
            OSStatus st=VTCompressionSessionCreate(kCFAllocatorDefault,W,H,kCMVideoCodecType_H264,NULL,(__bridge CFDictionaryRef)attrs,NULL,tv10Output,&stats,&enc);
            if(st==noErr&&enc){
                NSDictionary *props=@{(__bridge NSString*)kVTCompressionPropertyKey_RealTime:@YES,(__bridge NSString*)kVTCompressionPropertyKey_AllowFrameReordering:@NO,(__bridge NSString*)kVTCompressionPropertyKey_ProfileLevel:(__bridge NSString*)kVTProfileLevel_H264_Baseline_AutoLevel,(__bridge NSString*)kVTCompressionPropertyKey_AverageBitRate:@3000000,(__bridge NSString*)kVTCompressionPropertyKey_ExpectedFrameRate:@30,(__bridge NSString*)kVTCompressionPropertyKey_MaxKeyFrameInterval:@30};
                for(NSString *k in props){st=VTSessionSetProperty(enc,(__bridge CFStringRef)k,(__bridge CFTypeRef)props[k]);if(st!=noErr)break;}
                if(st==noErr)st=VTCompressionSessionPrepareToEncodeFrames(enc);
            }
            unsigned submitted=0;double sum=0,max=0,genSum=0;NSTimeInterval start=NSProcessInfo.processInfo.systemUptime;
            for(int i=0;st==noErr&&enc&&i<N&&!self.cancelled&&NSProcessInfo.processInfo.systemUptime-start<20;i++){
                @autoreleasepool{
                    NSTimeInterval g=NSProcessInfo.processInfo.systemUptime;
                    CVPixelBufferPoolRef pool=VTCompressionSessionGetPixelBufferPool(enc);
                    CVReturn cv=pool?CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault,pool,&pb):CVPixelBufferCreate(kCFAllocatorDefault,W,H,kCVPixelFormatType_32BGRA,(__bridge CFDictionaryRef)attrs,&pb);
                    if(cv!=kCVReturnSuccess||!pb){st=cv?cv:-1;break;}
                    if(CVPixelBufferGetPixelFormatType(pb)!=kCVPixelFormatType_32BGRA||CVPixelBufferLockBaseAddress(pb,0)!=kCVReturnSuccess){st=-1;break;}
                    uint8_t *base=CVPixelBufferGetBaseAddress(pb);size_t stride=CVPixelBufferGetBytesPerRow(pb);
                    if(!base||stride<(size_t)W*4){CVPixelBufferUnlockBaseAddress(pb,0);st=-1;break;}
                    for(int y=0;y<H;y++){uint32_t *row=(uint32_t*)(base+y*stride);
                        for(int x=0;x<W;x++){unsigned band=((x+i*5)/80+(y/140))&7;row[x]=0xff000000U|((band&1)?0x00e00000U:0)|((band&2)?0x0000e000U:0)|((band&4)?0x000000e0U:0);}}
                    CVPixelBufferUnlockBaseAddress(pb,0);genSum+=(NSProcessInfo.processInfo.systemUptime-g)*1000;
                    NSTimeInterval t=NSProcessInfo.processInfo.systemUptime;VTEncodeInfoFlags flags=0;
                    NSDictionary *opts=i==0?@{(__bridge NSString*)kVTEncodeFrameOptionKey_ForceKeyFrame:@YES}:nil;
                    st=VTCompressionSessionEncodeFrame(enc,pb,CMTimeMake(i,30),CMTimeMake(1,30),(__bridge CFDictionaryRef)opts,NULL,&flags);
                    if(st==noErr){submitted++;st=VTCompressionSessionCompleteFrames(enc,kCMTimeInvalid);}
                    CVPixelBufferRelease(pb);pb=NULL;double ms=(NSProcessInfo.processInfo.systemUptime-t)*1000;sum+=ms;max=MAX(max,ms);
                    if(stats.failed||stats.count!=submitted){st=-1;break;}
                }
            }
            if(pb)CVPixelBufferRelease(pb);
            if(enc){VTCompressionSessionInvalidate(enc);CFRelease(enc);}
            double elapsed=NSProcessInfo.processInfo.systemUptime-start;uint64_t raw=(uint64_t)stats.count*W*H*4;
            BOOL pass=!self.cancelled&&st==noErr&&stats.count==N&&stats.sets&&stats.firstIDR&&!stats.failed;
            NSString *summary=[NSString stringWithFormat:@"SUMMARY result=%@ status=%d submitted=%u encoded=%u callbackErrors=%u spsPps=%d firstSync=%d rawBGRABytes=%llu avcBytes=%llu avgGenerateMs=%.2f avgEncodeMs=%.2f maxEncodeMs=%.2f elapsed=%.3fs hardwareActive=unknown",pass?@"PASS":self.cancelled?@"CANCELLED":@"FAIL",(int)st,submitted,stats.count,stats.failed,stats.sets,stats.firstIDR,(unsigned long long)raw,(unsigned long long)stats.bytes,submitted?genSum/submitted:0,submitted?sum/submitted:0,max,elapsed];
            dispatch_async(dispatch_get_main_queue(),^{[self line:summary];self.running=NO;self.runButton.enabled=YES;self.fixtureButton.enabled=YES;});
        }
    });
}
@end

