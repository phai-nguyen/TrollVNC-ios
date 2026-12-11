// SPDX-License-Identifier: GPL-2.0-only
#import <ReplayKit/ReplayKit.h>
#import <CoreImage/CoreImage.h>
#import "TV105Password.inc"

static NSDictionary *tv105KeyItem(void) {
    return @{
        (__bridge NSString *)kSecClass: (__bridge NSString *)kSecClassGenericPassword,
        (__bridge NSString *)kSecAttrService: @"com.82flex.TrollVNCApp.live-rfb50",
        (__bridge NSString *)kSecAttrAccount: @"receiver-psk"
    };
}

static NSData *tv105LoadKey(OSStatus *status) {
    NSMutableDictionary *query = [tv105KeyItem() mutableCopy];
    query[(__bridge NSString *)kSecReturnData] = @YES;
    CFTypeRef value = NULL;
    *status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &value);
    id item = CFBridgingRelease(value);
    return *status == errSecSuccess && [item isKindOfClass:NSData.class] &&
        [(NSData *)item length] == 32 ? item : nil;
}

static OSStatus tv105SaveKey(NSData *key) {
    NSDictionary *query = tv105KeyItem();
    NSDictionary *values = @{
        (__bridge NSString *)kSecValueData: key,
        (__bridge NSString *)kSecAttrAccessible: (__bridge NSString *)kSecAttrAccessibleWhenUnlockedThisDeviceOnly
    };
    OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)values);
    if (status != errSecItemNotFound) return status;
    NSMutableDictionary *newItem = [query mutableCopy];
    [newItem addEntriesFromDictionary:values];
    return SecItemAdd((__bridge CFDictionaryRef)newItem, NULL);
}

// A mailbox retains just the latest ReplayKit pixel buffer. Encoding runs on
// the TLS worker and never blocks the ReplayKit callback.
@interface TV105Frames : NSObject
- (void)offer:(CVPixelBufferRef)pixel;
- (CVPixelBufferRef)copyLatest CF_RETURNS_RETAINED;
- (NSUInteger)count;
- (void)close;
@end

@implementation TV105Frames {
    CVPixelBufferRef _pixel;
    NSUInteger _count;
    BOOL _closed;
}
- (void)offer:(CVPixelBufferRef)pixel {
    if (!pixel) return;
    @synchronized (self) {
        if (_closed) return;
        if (_pixel) CVPixelBufferRelease(_pixel);
        _pixel = CVPixelBufferRetain(pixel);
        _count++;
    }
}
- (CVPixelBufferRef)copyLatest {
    @synchronized (self) {
        return _pixel ? CVPixelBufferRetain(_pixel) : NULL;
    }
}
- (NSUInteger)count {
    @synchronized (self) { return _count; }
}
- (void)close {
    @synchronized (self) {
        _closed = YES;
        if (_pixel) CVPixelBufferRelease(_pixel);
        _pixel = NULL;
    }
}
- (void)dealloc {
    [self close];
}
@end

@interface TV105LiveServer : UIViewController
@property(nonatomic,strong) UILabel *statusLabel;
@property(nonatomic,strong) UILabel *demoLabel;
@property(nonatomic,strong) UITextView *logView;
@property(nonatomic,strong) UIButton *startButton;
@property(nonatomic,strong) UIButton *passwordButton;
@property(nonatomic,strong) UITextField *portField;
@property(nonatomic,strong) TV105Frames *frames;
@property(nonatomic,copy) NSString *session;
@property(nonatomic) BOOL running, saving, capturePending, captureOwned, networkRunning, captureStopping;
@property(atomic) BOOL cancelled;
@end

@implementation TV105LiveServer
- (UIButton *)button:(NSString *)title action:(SEL)action {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:title forState:UIControlStateNormal];
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [button.heightAnchor constraintGreaterThanOrEqualToConstant:36].active = YES;
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"V10.5 · Chia sẻ trực tiếp";
    self.view.backgroundColor = UIColor.systemBackgroundColor;
    self.statusLabel = [UILabel new];
    self.statusLabel.numberOfLines = 0;
    self.statusLabel.text = @"Đặt mật khẩu riêng rồi bật chia sẻ. Receiver dùng IP, cổng và mật khẩu đó.";
    self.portField = [UITextField new];
    self.portField.borderStyle = UITextBorderStyleRoundedRect;
    self.portField.keyboardType = UIKeyboardTypeNumberPad;
    self.portField.placeholder = @"Cổng chia sẻ";
    self.portField.text = @"5902";
    self.passwordButton = [self button:@"Đặt hoặc đổi mật khẩu" action:@selector(configurePassword)];
    self.startButton = [self button:@"Bật chia sẻ trực tiếp" action:@selector(startLive)];
    self.demoLabel = [UILabel new];
    self.demoLabel.text = @"Kéo thanh bên dưới để thử hình · 0";
    self.demoLabel.textAlignment = NSTextAlignmentCenter;
    self.demoLabel.numberOfLines = 0;
    self.demoLabel.backgroundColor = UIColor.systemIndigoColor;
    self.demoLabel.textColor = UIColor.whiteColor;
    [self.demoLabel.heightAnchor constraintEqualToConstant:54].active = YES;
    UISlider *demo = [UISlider new];
    demo.accessibilityLabel = @"Thử chuyển động";
    [demo addTarget:self action:@selector(demoChanged:) forControlEvents:UIControlEventValueChanged];
    self.logView = [UITextView new];
    self.logView.editable = NO;
    self.logView.font = [UIFont monospacedSystemFontOfSize:11 weight:UIFontWeightRegular];
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[
        self.statusLabel, self.portField, self.passwordButton, self.startButton,
        self.demoLabel, demo, [self button:@"Dừng" action:@selector(cancelLive)],
        [self button:@"Xuất nhật ký TXT" action:@selector(exportLog)], self.logView
    ]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 5;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:stack];
    UILayoutGuide *g = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:g.topAnchor constant:10],
        [stack.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:12],
        [stack.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-12],
        [stack.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-8]
    ]];
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserver:self selector:@selector(backgrounded:)
                  name:UIApplicationDidEnterBackgroundNotification object:nil];
    [center addObserver:self selector:@selector(inactive:)
                  name:UIApplicationWillResignActiveNotification object:nil];
}

- (void)dealloc { [NSNotificationCenter.defaultCenter removeObserver:self]; }
- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    if (self.running) [self cancelLive];
}
- (void)backgrounded:(NSNotification *)notification { [self cancelLive]; }
- (void)inactive:(NSNotification *)notification {
    // The system permission UI can temporarily make the app inactive.
    if (!self.capturePending) [self cancelLive];
}

- (void)demoChanged:(UISlider *)slider {
    self.demoLabel.text = [NSString stringWithFormat:@"Thử hình trực tiếp · %.0f", slider.value * 100];
    self.demoLabel.backgroundColor = [UIColor colorWithHue:slider.value saturation:0.8 brightness:0.65 alpha:1];
}

- (void)configurePassword {
    if (self.running || self.saving) return;
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Mật khẩu chia sẻ"
        message:@"Dùng mật khẩu riêng, khó đoán, từ 16 ký tự ASCII hoặc 16–128 byte UTF-8."
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addTextFieldWithConfigurationHandler:^(UITextField *field) {
        field.placeholder = @"Mật khẩu mới";
        field.secureTextEntry = YES;
        field.autocorrectionType = UITextAutocorrectionTypeNo;
        field.autocapitalizationType = UITextAutocapitalizationTypeNone;
        field.spellCheckingType = UITextSpellCheckingTypeNo;
    }];
    [alert addAction:[UIAlertAction actionWithTitle:@"Hủy" style:UIAlertActionStyleCancel handler:nil]];
    __weak TV105LiveServer *weakSelf = self;
    __weak UIAlertController *weakAlert = alert;
    [alert addAction:[UIAlertAction actionWithTitle:@"Lưu" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        TV105LiveServer *me = weakSelf;
        if (!me || me.running) return;
        UITextField *field = weakAlert.textFields.firstObject;
        NSString *password = field.text;
        field.text = @"";
        me.saving = YES;
        me.startButton.enabled = NO;
        me.passwordButton.enabled = NO;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSData *key = tv105PasswordKey(password);
            OSStatus status = key ? tv105SaveKey(key) : errSecParam;
            dispatch_async(dispatch_get_main_queue(), ^{
                me.saving = NO;
                me.startButton.enabled = YES;
                me.passwordButton.enabled = YES;
                if (!key) me.statusLabel.text = @"Mật khẩu phải dài 16–128 byte UTF-8 và không có ký tự điều khiển.";
                else if (status == errSecSuccess) me.statusLabel.text = @"Đã lưu mật khẩu. Bấm Bật chia sẻ trực tiếp khi sẵn sàng.";
                else me.statusLabel.text = [NSString stringWithFormat:@"Không lưu được mật khẩu trong Keychain (%d).", (int)status];
            });
        });
    }]];
    [self presentViewController:alert animated:YES completion:nil];
}

- (void)log:(NSString *)line {
    NSString *entry = [NSString stringWithFormat:@"V10.5 RFB50 caseID=%s sessionID=%@ role=A11 %@\n",
        TV105_CASE, self.session, line];
    self.logView.text = [self.logView.text stringByAppendingString:entry];
}

- (void)releaseSessionIfIdle {
    if (self.capturePending || self.captureOwned || self.captureStopping || self.networkRunning) return;
    self.running = NO;
    self.startButton.enabled = YES;
    self.passwordButton.enabled = YES;
    self.portField.enabled = YES;
    self.frames = nil;
}

- (void)stopCapture {
    [self.frames close];
    if (!self.captureOwned || self.captureStopping) return;
    self.captureOwned = NO;
    self.captureStopping = YES;
    [[RPScreenRecorder sharedRecorder] stopCaptureWithHandler:^(NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            self.captureStopping = NO;
            if (error) [self log:[NSString stringWithFormat:@"CAPTURE_STOP code=%ld", (long)error.code]];
            [self releaseSessionIfIdle];
        });
    }];
}

- (void)cancelLive {
    if (!self.running || self.cancelled) return;
    self.cancelled = YES;
    self.statusLabel.text = @"Đã yêu cầu dừng chia sẻ.";
    [self log:@"STOP requested=1"];
    [self stopCapture];
    [self releaseSessionIfIdle];
}

- (void)startLive {
    if (self.running || self.saving || UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;
    NSInteger port = self.portField.text.integerValue;
    if (port < 1024 || port > 65535 || ![self.portField.text isEqualToString:@(port).stringValue]) {
        self.statusLabel.text = @"Nhập cổng từ 1024 đến 65535.";
        return;
    }
    OSStatus keyStatus;
    NSData *key = tv105LoadKey(&keyStatus);
    if (!key) {
        self.statusLabel.text = keyStatus == errSecItemNotFound ? @"Anh cần đặt mật khẩu chia sẻ trước." :
            [NSString stringWithFormat:@"Không đọc được khóa chia sẻ (%d).", (int)keyStatus];
        return;
    }
    RPScreenRecorder *recorder = [RPScreenRecorder sharedRecorder];
    if (!recorder.available || recorder.recording) {
        self.statusLabel.text = @"ReplayKit đang bận hoặc chưa sẵn sàng.";
        return;
    }
    [self.view endEditing:YES];
    self.session = NSUUID.UUID.UUIDString;
    self.logView.text = @"";
    self.frames = [TV105Frames new];
    self.running = YES;
    self.cancelled = NO;
    self.capturePending = YES;
    self.startButton.enabled = NO;
    self.passwordButton.enabled = NO;
    self.portField.enabled = NO;
    self.statusLabel.text = @"Đang bật ReplayKit cho ứng dụng này…";
    recorder.microphoneEnabled = NO;
    TV105Frames *frames = self.frames;
    __weak TV105LiveServer *weakSelf = self;
    [recorder startCaptureWithHandler:^(CMSampleBufferRef sample, RPSampleBufferType type, NSError *error) {
        if (error) {
            dispatch_async(dispatch_get_main_queue(), ^{
                TV105LiveServer *me = weakSelf;
                if (me && me.frames == frames && !me.cancelled) {
                    [me log:[NSString stringWithFormat:@"CAPTURE_ERROR code=%ld", (long)error.code]];
                    [me cancelLive];
                }
            });
            return;
        }
        if (type == RPSampleBufferTypeVideo && sample && CMSampleBufferDataIsReady(sample))
            [frames offer:CMSampleBufferGetImageBuffer(sample)];
    } completionHandler:^(NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            self.capturePending = NO;
            if (error) {
                [self log:[NSString stringWithFormat:@"CAPTURE_START failed=1 code=%ld", (long)error.code]];
                self.statusLabel.text = @"ReplayKit chưa bắt đầu chia sẻ.";
                [frames close];
                [self releaseSessionIfIdle];
                return;
            }
            self.captureOwned = YES;
            // Let ReplayKit's system consent UI dismiss before opening the listener.
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
                if (self.frames != frames) return;
                if (self.cancelled || UIApplication.sharedApplication.applicationState != UIApplicationStateActive) {
                    [self cancelLive];
                    [self stopCapture];
                    [self releaseSessionIfIdle];
                    return;
                }
                [self startListener:(uint16_t)port key:key frames:frames];
            });
        });
    }];
}

- (void)startListener:(uint16_t)port key:(NSData *)key frames:(TV105Frames *)frames {
    self.networkRunning = YES;
    NSString *session = self.session;
    [self log:@"CAPTURE_START ok=1 scope=app-foreground audio=disabled"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            BOOL (^cancelled)(void) = ^BOOL { return self.cancelled; };
            void (^say)(NSString *) = ^(NSString *line) {
                dispatch_async(dispatch_get_main_queue(), ^{ [self log:line]; });
            };
            TV103Listener *listener = [[TV103Listener alloc] initWithPort:port key:key];
            const char *reason = "tls-listen";
            unsigned sent = 0;
            TV103TLS *connection = nil;
            BOOL attemptedEncode = NO;
            if (listener && [listener ready:tv102Milliseconds()+5000 cancelled:cancelled]) {
                say([NSString stringWithFormat:@"LISTEN port=%u source=replaykit-app transport=RFB3.8-TLS", (unsigned)port]);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (!self.cancelled) self.statusLabel.text = @"Đang chia sẻ trong ứng dụng · Chờ Receiver tối đa 60 giây.";
                });
                NSString *code = tv103InnerCode(key);
                int64_t deadline = tv102Milliseconds() + 60000;
                for (unsigned attempt = 1; attempt <= 5 && !cancelled(); attempt++) {
                    connection = [listener accept:deadline cancelled:cancelled];
                    reason = "receiver-timeout";
                    if (!connection) break;
                    if (![connection ready:MIN(deadline,tv102Milliseconds()+5000)]) {
                        reason = "tls-handshake";
                        say([NSString stringWithFormat:@"TLS_REJECT attempt=%u", attempt]);
                        [connection close];
                        continue;
                    }
                    TV102Socket wire = {.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)connection,.runtime=1,.live=1};
                    uint8_t challenge[16];
                    arc4random_buf(challenge,sizeof(challenge));
                    reason = tv102ServerHandshake(wire,session.UTF8String,challenge,tv102AuthResponse,(void *)code.UTF8String);
                    if (reason) {
                        [connection close];
                        say([NSString stringWithFormat:@"REJECT attempt=%u reason=%s",attempt,reason]);
                        continue;
                    }
                    [listener close];
                    if (cancelled()) { reason = "cancelled"; break; }
                    say(@"TLS_READY version=TLS1.2 cipher=0x00a8 auth=password-PSK runtimeVerified=1");
                    say(@"NEGOTIATED encoding=50 source=replaykit-app input=disabled");
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (!self.cancelled) self.statusLabel.text = @"Đang truyền hình trực tiếp · Kéo thanh để thấy thay đổi.";
                    });
                    CIContext *context = [CIContext contextWithOptions:nil];
                    CGRect bounds = CGRectMake(0,0,TV104Width,TV104Height);
                    CIImage *matte = [[CIImage imageWithColor:[CIColor colorWithRed:0 green:0 blue:0 alpha:1]] imageByCroppingToRect:bounds];
                    CGColorSpaceRef color = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                    attemptedEncode = YES;
                    sent = tv104SendEncoded(wire,say,cancelled,^BOOL(CVPixelBufferRef target) {
                        CVPixelBufferRef source = NULL;
                        int64_t until = tv102Milliseconds() + 2000;
                        while (!cancelled() && tv102Milliseconds() < until && !(source = [frames copyLatest])) usleep(10000);
                        if (!source) return NO;
                        CIImage *image = [CIImage imageWithCVPixelBuffer:source];
                        CGRect extent = image.extent;
                        BOOL valid = !CGRectIsEmpty(extent) && !CGRectIsInfinite(extent);
                        if (valid) {
                            CGFloat scale = MIN(TV104Width/extent.size.width, TV104Height/extent.size.height);
                            image = [image imageByApplyingTransform:CGAffineTransformMakeTranslation(-extent.origin.x,-extent.origin.y)];
                            image = [image imageByApplyingTransform:CGAffineTransformMakeScale(scale,scale)];
                            image = [image imageByApplyingTransform:CGAffineTransformMakeTranslation(
                                (TV104Width-image.extent.size.width)/2, (TV104Height-image.extent.size.height)/2)];
                            [context render:[image imageByCompositingOverImage:matte] toCVPixelBuffer:target
                                bounds:bounds colorSpace:color];
                        }
                        CVPixelBufferRelease(source);
                        return valid;
                    });
                    if (color) CGColorSpaceRelease(color);
                    break;
                }
            }
            [connection close];
            [listener close];
            if (!attemptedEncode)
                say([NSString stringWithFormat:@"SUMMARY result=%@ reason=%s sent=0/600",
                    cancelled()?@"CANCELLED":@"FAIL",reason ?: "not-started"]);
            say([NSString stringWithFormat:@"CAPTURE_FRAMES callbacks=%lu",(unsigned long)frames.count]);
            dispatch_async(dispatch_get_main_queue(), ^{
                self.networkRunning = NO;
                self.statusLabel.text = sent == TV105FramesLimit ? @"PASS · Đã gửi 600 khung trực tiếp" :
                    self.cancelled ? @"Đã dừng chia sẻ." : @"Phiên đã kết thúc. Xem nhật ký TXT.";
                self.cancelled = YES;
                [self stopCapture];
                [self releaseSessionIfIdle];
            });
        }
    });
}

- (void)exportLog {
    if (self.running || !self.logView.text.length) return;
    NSURL *url = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:@"TrollVNC-V10.5-Live.txt"]];
    if (![self.logView.text writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:NULL]) {
        self.statusLabel.text = @"Không thể tạo TXT.";
        return;
    }
    UIActivityViewController *share = [[UIActivityViewController alloc] initWithActivityItems:@[url] applicationActivities:nil];
    share.popoverPresentationController.sourceView = self.view;
    share.popoverPresentationController.sourceRect = self.view.bounds;
    [self presentViewController:share animated:YES completion:nil];
}
@end
