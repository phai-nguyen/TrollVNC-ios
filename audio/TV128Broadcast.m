// SPDX-License-Identifier: GPL-2.0-only
#import <ReplayKit/ReplayKit.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <AudioToolbox/AudioToolbox.h>
#import "TV128Control.h"
#import "TV128Crypto.h"
#import "TV128PCM.h"

@interface TV128Broadcast : RPBroadcastSampleHandler {
    NSDictionary *_peer;
    NSData *_token;
    SecKeyRef _pub;
    int _fd;
    uint64_t _seq;
    unsigned _mode;
    BOOL _paused, _ended;
    dispatch_source_t _timer;
    TV128PCM _converter;
}
- (void)sendSamples:(const int16_t *)samples mode:(unsigned)mode;
- (void)emitSamples:(const int16_t *)samples;
@end

static void tv128Emit(void *context,const int16_t *samples) {
    TV128Broadcast *handler=(__bridge TV128Broadcast *)context;
    [handler emitSamples:samples];
}

@implementation TV128Broadcast
- (void)emitSamples:(const int16_t *)samples { [self sendSamples:samples mode:_mode]; }
- (instancetype)init {
    if ((self=[super init])) _fd=-1;
    return self;
}
- (void)dealloc {
    if (_timer) dispatch_source_cancel(_timer);
    if (_fd>=0) close(_fd);
    if (_pub) CFRelease(_pub);
}
- (void)sendSamples:(const int16_t *)samples mode:(unsigned)mode {
    if (_fd<0 || !_pub || _token.length!=16) return;
    uint8_t packet[TV128PacketSize];
    tv128Pack(packet,_token.bytes,mode,++_seq,samples);
    NSData *box=tv128Seal(_pub,[NSData dataWithBytes:packet length:sizeof(packet)]);
    if (box.length && box.length<=1200) send(_fd,box.bytes,box.length,MSG_DONTWAIT);
}
- (void)endWithReason:(NSString *)message {
    NSString *session=nil;
    @synchronized(self) {
        if (_ended) return;
        _ended=YES;
        if (_timer) { dispatch_source_cancel(_timer); _timer=nil; }
        [self sendSamples:NULL mode:0];
        if (_fd>=0) { close(_fd); _fd=-1; }
        session=_peer[@"id"];
        _peer=nil;
        _mode=0;
        memset(&_converter,0,sizeof(_converter));
    }
    if (session) tv128Control([NSString stringWithFormat:@"audio %@ end",session]);
    if (message) [self finishBroadcastWithError:[NSError errorWithDomain:@"TrollVNC.Audio"
                    code:1 userInfo:@{NSLocalizedDescriptionKey:message}]];
}
- (void)checkSession {
    NSDictionary *original;
    @synchronized(self) {
        if (_ended) return;
        original=_peer;
    }
    NSString *cmd=[NSString stringWithFormat:@"audio %@ live",original[@"id"]];
    NSDictionary *peer=tv128Control(cmd);
    if (!peer) peer=tv128Control(cmd); // retry transport failure only, never a stale session
    for (NSString *key in @[@"id",@"host",@"port",@"token",@"key"]) {
        if (![original[key] isEqual:peer[key]]) {
            [self endWithReason:@"Đã ngắt phiên âm thanh. Hãy kết nối lại Receiver rồi chọn loa trên A11."];
            return;
        }
    }
    unsigned mode=[peer[@"mode"] unsignedIntValue];
    if (mode!=1 && mode!=2) {
        [self endWithReason:@"Đã ngừng gửi tiếng đến A14."];
        return;
    }
    @synchronized(self) {
        if (!_ended) _mode=mode;
    }
}
- (void)broadcastStartedWithSetupInfo:(NSDictionary<NSString *,NSObject *> *)info {
    NSDictionary *peer=tv128Control(@"audio");
    _mode=[peer[@"mode"] unsignedIntValue];
    if (!peer[@"id"] || (_mode!=1 && _mode!=2)) {
        [self endWithReason:@"Mở TrollVNC trên A11, kết nối Receiver rồi chọn Chỉ A14 hoặc Cả hai."];
        return;
    }
    _peer=peer;
    if (!tv128Share(_mode,AVAudioSession.sharedInstance.outputVolume)) {
        [self endWithReason:@"Âm lượng A11 đã thay đổi. Kiểm tra lại thanh âm lượng rồi xác nhận chế độ."];
        return;
    }
    _token=[[NSData alloc] initWithBase64EncodedString:peer[@"token"] options:0];
    _pub=tv128Import([[NSData alloc] initWithBase64EncodedString:peer[@"key"] options:0]);
    _seq=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000;
    int port=[peer[@"port"] intValue];
    struct sockaddr_in a={.sin_len=sizeof(a),.sin_family=AF_INET,.sin_port=htons(port)};
    if (!_pub || _token.length!=16 || port<1024 || port>65535 ||
        inet_pton(AF_INET,[peer[@"host"] UTF8String],&a.sin_addr)!=1 ||
        (_fd=socket(AF_INET,SOCK_DGRAM,0))<0 || connect(_fd,(struct sockaddr *)&a,sizeof(a))) {
        [self endWithReason:@"Không mở được đường truyền tiếng trên Wi-Fi. Hãy kiểm tra kết nối."];
        return;
    }
    [self checkSession];
    if (_ended) return;
    [self sendSamples:NULL mode:_mode];
    _timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,
            dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0));
    __weak typeof(self) weakSelf=self;
    dispatch_source_set_timer(_timer,dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC/2),
                              NSEC_PER_SEC/2,20*NSEC_PER_MSEC);
    dispatch_source_set_event_handler(_timer,^{ [weakSelf checkSession]; });
    dispatch_resume(_timer);
}
- (void)broadcastPaused {
    @synchronized(self) {
        _paused=YES;
        memset(&_converter,0,sizeof(_converter));
        [self sendSamples:NULL mode:0];
    }
}
- (void)broadcastResumed {
    [self checkSession];
    @synchronized(self) { _paused=NO; }
}
- (void)broadcastFinished { [self endWithReason:nil]; }

- (void)processSampleBuffer:(CMSampleBufferRef)sample withType:(RPSampleBufferType)type {
    if (type!=RPSampleBufferTypeAudioApp || !sample || !CMSampleBufferDataIsReady(sample)) return;
    @autoreleasepool {
        CMFormatDescriptionRef fmt=CMSampleBufferGetFormatDescription(sample);
        if (!fmt) return;
        const AudioStreamBasicDescription *f=CMAudioFormatDescriptionGetStreamBasicDescription(fmt);
        if (!f || f->mFormatID!=kAudioFormatLinearPCM || (f->mFormatFlags & kAudioFormatFlagIsBigEndian) ||
            !(f->mSampleRate>=8000 && f->mSampleRate<=192000)) return;
        unsigned channels=f->mChannelsPerFrame;
        BOOL planar=(f->mFormatFlags & kAudioFormatFlagIsNonInterleaved)!=0;
        BOOL fp=(f->mFormatFlags & kAudioFormatFlagIsFloat)!=0;
        unsigned width=f->mBitsPerChannel/8;
        if ((channels!=1 && channels!=2) || (!fp && !(f->mFormatFlags & kAudioFormatFlagIsSignedInteger)) ||
            (f->mBitsPerChannel!=16 && f->mBitsPerChannel!=32) ||
            f->mBytesPerFrame!=width*(planar?1:channels)) return;
        CMItemCount frames=CMSampleBufferGetNumSamples(sample);
        if (frames<=0 || frames>192000) return;
        struct { UInt32 count; AudioBuffer buffers[2]; } list={0};
        CMBlockBufferRef retained=NULL;
        OSStatus err=CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample,NULL,
            (AudioBufferList *)&list,sizeof(list),NULL,NULL,0,&retained);
        BOOL ok=!err && list.count==(planar?channels:1);
        for (unsigned i=0;ok && i<list.count;i++) {
            AudioBuffer b=list.buffers[i];
            ok=b.mData && b.mNumberChannels==(planar?1:channels) &&
                b.mDataByteSize>=frames*f->mBytesPerFrame;
        }
        if (ok) {
            @synchronized(self) {
                if (!_ended && !_paused && _mode)
                    tv128Convert(&_converter,list.buffers[0].mData,list.count>1?list.buffers[1].mData:NULL,
                        (unsigned)frames,(unsigned)f->mSampleRate,channels,width,fp,tv128Emit,(__bridge void *)self);
            }
        }
        if (retained) CFRelease(retained);
    }
}
@end
