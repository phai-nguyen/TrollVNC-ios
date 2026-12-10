// SPDX-License-Identifier: GPL-2.0-only
#import "TV102SampleAuth.inc"

@interface TV102SampleServer : UIViewController
@property(nonatomic,strong) UITextField *portField;
@property(nonatomic,strong) UILabel *statusLabel;
@property(nonatomic,strong) UITextView *output;
@property(nonatomic,strong) UIButton *startButton;
@property(nonatomic) BOOL running;
@property(atomic) BOOL cancelled;
@end

static int tv102ServerCancelled(void *context) {
    return ((__bridge TV102SampleServer *)context).cancelled;
}

static void tv102ServerRejected(void *context,unsigned attempt,const char *error) {
    void (^notify)(unsigned,const char *)=(__bridge void (^)(unsigned,const char *))context;
    notify(attempt,error);
}

@implementation TV102SampleServer
- (UIButton *)button:(NSString *)title action:(SEL)action {
    UIButton *button=[UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:title forState:UIControlStateNormal];
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [button.heightAnchor constraintEqualToConstant:44].active=YES;
    return button;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=@"V10.2.1 · Mẫu H.264 qua RFB";
    self.view.backgroundColor=UIColor.systemBackgroundColor;
    _portField=[UITextField new];
    _portField.borderStyle=UITextBorderStyleRoundedRect;
    _portField.keyboardType=UIKeyboardTypeNumberPad;
    _portField.placeholder=@"Cổng TCP thử nghiệm";
    _portField.text=@"5902";
    _statusLabel=[UILabel new];
    _statusLabel.numberOfLines=0;
    _statusLabel.text=@"Cổng thử mặc định là 5902. Nhấn Phát để tạo mã kết nối riêng cho mẫu video.";
    _output=[UITextView new];
    _output.editable=NO;
    _output.font=[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];
    _startButton=[self button:@"Phát 120 khung mẫu" action:@selector(startSample)];
    UIStackView *stack=[[UIStackView alloc]initWithArrangedSubviews:@[_statusLabel,_portField,_startButton,
        [self button:@"Dừng" action:@selector(cancelSample)], [self button:@"Xuất nhật ký TXT" action:@selector(exportSampleLog)],_output]];
    stack.axis=UILayoutConstraintAxisVertical;
    stack.spacing=8;
    stack.translatesAutoresizingMaskIntoConstraints=NO;
    [self.view addSubview:stack];
    UILayoutGuide *g=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[[stack.topAnchor constraintEqualToAnchor:g.topAnchor constant:12],
        [stack.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:12],
        [stack.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-12],
        [stack.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-12]]];
    [[NSNotificationCenter defaultCenter]addObserver:self selector:@selector(resignActive:)
        name:UIApplicationDidEnterBackgroundNotification object:nil];
}
- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }
- (void)viewWillDisappear:(BOOL)animated { [super viewWillDisappear:animated]; [self cancelSample]; }
- (void)resignActive:(NSNotification *)note { [self cancelSample]; }
- (void)cancelSample { self.cancelled=YES; if(self.running)self.statusLabel.text=@"Đang dừng phiên mẫu…"; }
- (void)exportSampleLog {
    if(self.running || !self.output.text.length)return;
    NSURL *url=[NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:@"TrollVNC-V10.2.1-RFB.txt"]];
    if(![self.output.text writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:NULL]) {
        self.statusLabel.text=@"Không thể tạo TXT."; return;
    }
    UIActivityViewController *share=[[UIActivityViewController alloc]initWithActivityItems:@[url] applicationActivities:nil];
    share.popoverPresentationController.sourceView=self.view;
    share.popoverPresentationController.sourceRect=self.view.bounds;
    [self presentViewController:share animated:YES completion:nil];
}
- (void)startSample {
    if(self.running || UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    [self.view endEditing:YES];
    NSString *portText=self.portField.text;
    NSInteger port=portText.integerValue;
    if(port<1024||port>65535||![portText isEqualToString:@(port).stringValue]) {
        self.statusLabel.text=@"Nhập cổng TCP từ 1024 đến 65535.";return;
    }
    NSString *code=[NSString stringWithFormat:@"%08u",arc4random_uniform(100000000)];
    NSString *sessionID=NSUUID.UUID.UUIDString;
    self.cancelled=NO;
    self.running=YES;
    self.startButton.enabled=NO;
    self.portField.enabled=NO;
    self.output.text=@"";
    self.statusLabel.text=@"Đang mở cổng thử…";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool {
            void (^log)(NSString *)=^(NSString *line){
                NSString *entry=[NSString stringWithFormat:@"V10.2 RFB50 caseID=%s sessionID=%@ role=A11 %@",TV101_CASE_ID,sessionID,line];
                dispatch_async(dispatch_get_main_queue(),^{ self.output.text=[self.output.text stringByAppendingFormat:@"%@\n",entry]; });
            };
            NSString *reason=@"complete";
            unsigned frames=0,updates=0;
            size_t pos=0;
            int listener=-1;
            TV102Socket peer={.fd=-1,.cancelled=tv102ServerCancelled,.context=(__bridge void *)self};
            NSData *base64=[NSData dataWithBytes:tv101FixtureBase64 length:sizeof(tv101FixtureBase64)-1];
            NSData *fixture=[[NSData alloc]initWithBase64EncodedData:base64 options:0];
            NSMutableData *sent=[NSMutableData data];
            NSMutableData *stream=[NSMutableData data];
            NSTimeInterval began=NSProcessInfo.processInfo.systemUptime;
            do {
                if(![tv101SHA(fixture?:[NSData data]) isEqualToString:@TV101_FIXTURE_SHA]){reason=@"fixture-integrity";break;}
                struct sockaddr_in address;
                tv102IPv4("0.0.0.0",(uint16_t)port,&address);
                listener=socket(AF_INET,SOCK_STREAM,0);
                if(listener<0||!tv102Nonblocking(listener)){reason=@"socket";break;}
                int reuse=1;
                setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse));
                if(bind(listener,(const struct sockaddr *)&address,sizeof(address))<0||listen(listener,1)<0){
                    reason=errno==EADDRINUSE?@"port-in-use":@"listen";break;
                }
                log([NSString stringWithFormat:@"LISTEN port=%ld source=frozen-synthetic transport=RFB3.8-TCP auth=VNC-test-code",(long)port]);
                dispatch_async(dispatch_get_main_queue(),^{ if(!self.cancelled)self.statusLabel.text=[NSString stringWithFormat:@"Cổng %ld · Mã thử %@\nMở Receiver trong vòng 60 giây.",(long)port,code]; });
                void (^rejected)(unsigned,const char *)=^(unsigned attempt,const char *error){
                    log([NSString stringWithFormat:@"REJECT attempt=%u reason=%s retry=%d",attempt,error,attempt<5]);
                    dispatch_async(dispatch_get_main_queue(),^{
                        if(!self.cancelled)self.statusLabel.text=[NSString stringWithFormat:@"Cổng %ld · Mã thử %@\nLần %u chưa thành công (%s). Chọn H.264 mẫu trên Receiver và nhập lại mã.",(long)port,code,attempt,error];
                    });
                };
                const char *error=tv102AcceptSample(listener,&peer,sessionID.UTF8String,tv102AuthResponse,
                    (void *)code.UTF8String,tv102ServerRejected,(__bridge void *)rejected);
                close(listener);listener=-1;
                if(error){reason=@(error);break;}
                log(@"NEGOTIATED encoding=50 input=disabled");
                began=NSProcessInfo.processInfo.systemUptime;
                int64_t deadline=tv102Milliseconds()+20000;
                for(;;) {
                    size_t start=pos;
                    TV101Rect rect;
                    int next=tv101ReadUpdate(fixture.bytes,fixture.length,&pos,&rect);
                    if(next==0)break;
                    if(next<0||updates>=TV102_UPDATES){reason=@"fixture-framing";break;}
                    if(!tv102ReceiveRequest(peer,deadline)){reason=@"update-request";break;}
                    if(rect.length && tv102Milliseconds()>=deadline){reason=@"timeout";break;}
                    if(rect.length) {
                        // Nominal 30 fps. Schedule against a fixed origin to avoid accumulating drift.
                        double delay=began+frames/30.0-NSProcessInfo.processInfo.systemUptime;
                        if(delay>0)usleep((useconds_t)(delay*1000000));
                    }
                    const uint8_t *packet=(const uint8_t *)fixture.bytes+start;
                    if(!tv102Write(peer,packet,pos-start,deadline)){reason=@"update-send";break;}
                    [sent appendBytes:packet length:pos-start];
                    updates++;
                    if(rect.length){
                        [stream appendBytes:rect.data length:rect.length];
                        frames++;
                    }
                }
            }while(0);
            if(peer.fd>=0)close(peer.fd);
            if(listener>=0)close(listener);
            NSString *fixtureHash=tv101SHA(sent),*streamHash=tv101SHA(stream);
            BOOL pass=[reason isEqualToString:@"complete"]&&updates==TV102_UPDATES&&frames==120&&
                [fixtureHash isEqualToString:@TV101_FIXTURE_SHA]&&[streamHash isEqualToString:@TV101_STREAM_SHA];
            if(!pass&&[reason isEqualToString:@"complete"])reason=@"count-or-hash";
            BOOL cancelled=self.cancelled;
            log([NSString stringWithFormat:@"SUMMARY result=%@ reason=%@ sent=%u/120 updates=%u fixtureBytes=%lu bitstreamBytes=%lu fixtureSHA256=%@ bitstreamSHA256=%@ elapsed=%.3fs",
                pass?@"PASS":cancelled?@"CANCELLED":@"FAIL",reason,frames,updates,(unsigned long)sent.length,(unsigned long)stream.length,fixtureHash,streamHash,NSProcessInfo.processInfo.systemUptime-began]);
            dispatch_async(dispatch_get_main_queue(),^{
                self.running=NO;self.startButton.enabled=YES;self.portField.enabled=YES;
                if([reason isEqualToString:@"port-in-use"])self.statusLabel.text=@"Cổng đang được dùng. Chọn cổng khác rồi thử lại.";
                else self.statusLabel.text=[NSString stringWithFormat:@"%@ · %u/120 khung đã gửi",pass?@"PASS":cancelled?@"Đã dừng":@"FAIL",frames];
            });
        }
    });
}
@end
