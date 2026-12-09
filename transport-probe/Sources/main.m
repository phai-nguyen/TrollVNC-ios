// SPDX-License-Identifier: GPL-2.0-only
#import <UIKit/UIKit.h>
#import <MultipeerConnectivity/MultipeerConnectivity.h>
#include <string.h>
#include <stdint.h>

static NSString *const Service=@"tvnc-v9-probe";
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
@property(nonatomic,strong) NSArray<NSData *> *frames;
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
    [super viewDidLoad];self.view.backgroundColor=UIColor.systemBackgroundColor;self.title=@"V9 Transport Probe";
    UILabel *title=[UILabel new];title.text=@"TrollVNC V9 · AVC mẫu";title.font=[UIFont boldSystemFontOfSize:26];title.numberOfLines=0;
    UILabel *note=[UILabel new];note.text=@"Chỉ gửi video mẫu tổng hợp, không đọc màn hình, không điều khiển thiết bị. Chọn Receiver trên hai máy, xác nhận ghép nối rồi nhấn Bắt đầu. Giữ ứng dụng ở tiền cảnh.";note.numberOfLines=0;
    _status=[UILabel new];_status.numberOfLines=0;_status.text=@"Chưa ghép nối";
    _pairButton=[self button:@"Ghép nối Receiver" action:@selector(pair)];
    _startButton=[self button:@"Bắt đầu gửi 120 khung mẫu" action:@selector(startTransfer)];_startButton.enabled=NO;
    _stopButton=[self button:@"Dừng và ngắt kết nối" action:@selector(stop)];
    UIButton *export=[self button:@"Chia sẻ nhật ký" action:@selector(exportLog)];
    _logView=[UITextView new];_logView.editable=NO;_logView.font=[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];_logView.backgroundColor=UIColor.secondarySystemBackgroundColor;[_logView.heightAnchor constraintGreaterThanOrEqualToConstant:180].active=YES;
    UIStackView *stack=[[UIStackView alloc]initWithArrangedSubviews:@[title,note,_status,_pairButton,_startButton,_stopButton,export,_logView]];
    stack.axis=UILayoutConstraintAxisVertical;stack.spacing=12;stack.translatesAutoresizingMaskIntoConstraints=NO;
    UIScrollView *scroll=[UIScrollView new];scroll.translatesAutoresizingMaskIntoConstraints=NO;[self.view addSubview:scroll];[scroll addSubview:stack];
    UILayoutGuide *safe=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[[scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],[scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],[scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],[scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],[stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:16],[stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-16],[stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:16],[stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-16],[stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-32]]];
    [[NSNotificationCenter defaultCenter]addObserver:self selector:@selector(background:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    [self line:@"V9P BEGIN synthetic-only encryption=required"];
}
- (void)line:(NSString*)s{
    NSString *line=[NSString stringWithFormat:@"%.3f %@\n",NSProcessInfo.processInfo.systemUptime,s];
    NSString *all=[(_logView.text?:@"") stringByAppendingString:line];
    _logView.text=all.length>24000?[all substringFromIndex:all.length-24000]:all;
    NSLog(@"%@",s);
}
- (BOOL)loadFixture{
    NSURL *u=[NSBundle.mainBundle URLForResource:@"h264-probe" withExtension:@"avcpack"];
    NSData *d=u?[NSData dataWithContentsOfURL:u]:nil;
    if(d.length<4||d.length>16*1024*1024||memcmp(d.bytes,"TVP1",4))return NO;
    NSUInteger p=4;uint32_t n=0;
    NSData *s=field(d,&p,65536),*q=field(d,&p,65536);
    if(!s||!q||(((const uint8_t*)s.bytes)[0]&31)!=7||(((const uint8_t*)q.bytes)[0]&31)!=8||!get32(d,&p,&n)||n!=120)return NO;
    NSMutableArray *frames=[NSMutableArray array];
    for(uint32_t i=0;i<n;i++){NSData *au=field(d,&p,2*1024*1024);if(!au||!validAU(au,i==0))return NO;[frames addObject:au];}
    if(p!=d.length)return NO;
    _sps=s;_pps=q;_frames=[frames copy];
    [self line:[NSString stringWithFormat:@"fixture valid=1 frames=%lu bytes=%lu",(unsigned long)_frames.count,(unsigned long)d.length]];return YES;
}
- (void)pair{
    [self reset:@"new-pair"];
    if(![self loadFixture]){_status.text=@"Lỗi dữ liệu mẫu";return;}
    NSString *name=[@"V9-Sender-" stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:6]];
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
    _generation++;_active=NO;_awaiting=NO;_browsing=NO;_startButton.enabled=NO;_pairButton.enabled=YES;
    MCSession *old=_session;_session=nil;_target=nil;old.delegate=nil;[old disconnect];
    _status.text=[@"Đã dừng · " stringByAppendingString:reason];[self line:[@"stop " stringByAppendingString:reason]];
}
- (void)stop{[self reset:@"user"];}
- (void)background:(NSNotification*)n{[self reset:@"background"];}
- (void)startTransfer{
    if(_active||_browsing||!_target||_session.connectedPeers.count!=1||![_session.connectedPeers containsObject:_target]||_frames.count!=120||UIApplication.sharedApplication.applicationState!=UIApplicationStateActive)return;
    _active=YES;_awaiting=NO;_generation++;_seq=0;_started=NSProcessInfo.processInfo.systemUptime;_sumAck=0;_maxAck=0;_payloadBytes=0;
    _startButton.enabled=NO;_pairButton.enabled=NO;_status.text=@"Đang gửi video mẫu…";
    [self line:@"transfer begin config+120 frames"];
    [self sendNext];
}
- (void)sendNext{
    if(!_active||_awaiting||_seq>120)return;
    NSMutableData *msg=[NSMutableData data];
    if(_seq==0){
        [msg appendBytes:"TV9C" length:4];put32(msg,0);put32(msg,628);put32(msg,1116);put32(msg,30);put32(msg,120);putField(msg,_sps);putField(msg,_pps);
    }else{
        NSData *au=_frames[_seq-1];[msg appendBytes:"TV9F" length:4];put32(msg,_seq);putField(msg,au);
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
    _awaiting=NO;double ms=(NSProcessInfo.processInfo.systemUptime-_sentAt)*1000;
    if(seq>0){_sumAck+=ms;_maxAck=MAX(_maxAck,ms);}
    if(seq==0||seq==1||seq%30==0)[self line:[NSString stringWithFormat:@"ack seq=%u elapsedMs=%.2f",seq,ms]];
    if(seq==120){
        double elapsed=NSProcessInfo.processInfo.systemUptime-_started;
        NSString *summary=[NSString stringWithFormat:@"SUMMARY acked=120 elapsed=%.3fs fps=%.2f ackAvgMs=%.2f ackMaxMs=%.2f appBytes=%lu",elapsed,120/MAX(elapsed,.001),_sumAck/120,_maxAck,(unsigned long)_payloadBytes];
        [self line:summary];[self reset:@"complete"];_status.text=@"PASS transport · 120/120 ACK";return;
    }
    _seq++;
    NSUInteger gen=_generation;
    // Pace to at most 30fps, one message outstanding; ACK timeout stops.
    double delay=MAX(0,1.0/30-(NSProcessInfo.processInfo.systemUptime-_sentAt));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,(int64_t)(delay*NSEC_PER_SEC)),dispatch_get_main_queue(),^{if(self.active&&self.generation==gen)[self sendNext];});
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
