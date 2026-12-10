// SPDX-License-Identifier: GPL-2.0-only
// Synchronous bounded adapter, called ONLY from a worker (never the Network queue).
#import <Foundation/Foundation.h>
#import <Network/Network.h>
#import <Security/Security.h>
#import "TV102SampleRFB.h"

static NSData *tv103Key(NSString *text) {
    if(text.length!=64)return nil;
    uint8_t bytes[32];
    for(unsigned i=0;i<32;i++){
        unsigned value=0;
        for(unsigned j=0;j<2;j++){
            unichar c=[text characterAtIndex:2*i+j];
            unsigned digit=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:99;
            if(digit>15)return nil;value=value*16+digit;
        }
        bytes[i]=(uint8_t)value;
    }
    return [NSData dataWithBytes:bytes length:32];
}
static NSString *tv103NewPassword(void){
    uint8_t bytes[32];if(SecRandomCopyBytes(kSecRandomDefault,sizeof(bytes),bytes)!=errSecSuccess)return nil;
    NSMutableString *s=[NSMutableString stringWithCapacity:64];
    for(unsigned i=0;i<32;i++)[s appendFormat:@"%02x",bytes[i]];
    return s;
}
// Inner VNC challenge is retained for wire compatibility. TLS-PSK is the authentication.
static NSString *tv103InnerCode(NSData *key){
    const uint8_t *b=key.bytes;NSMutableString *s=[NSMutableString new];
    for(unsigned i=0;i<8;i++)[s appendFormat:@"%u",b[i]%10];return s;
}
static nw_parameters_t tv103Parameters(NSData *key){
    if(key.length!=32)return nil;
    nw_parameters_t p=nw_parameters_create_secure_tcp(^(nw_protocol_options_t options){
        sec_protocol_options_t tls=nw_tls_copy_sec_protocol_options(options);
        sec_protocol_options_set_min_tls_protocol_version(tls,(tls_protocol_version_t)0x0303);
        sec_protocol_options_set_max_tls_protocol_version(tls,(tls_protocol_version_t)0x0303);
        sec_protocol_options_append_tls_ciphersuite(tls,(tls_ciphersuite_t)0x00a8);
        sec_protocol_options_set_tls_resumption_enabled(tls,false);
        sec_protocol_options_set_tls_tickets_enabled(tls,false);
        sec_protocol_options_set_tls_false_start_enabled(tls,false);
        // No certificate bypass/verify-always-true block. Only a PSK suite is accepted.
        NSData *copy=[key copy];
        dispatch_data_t secret=dispatch_data_create(copy.bytes,copy.length,dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{(void)copy;});
        static const char label[]="TrollVNC-TLS50-v1";
        dispatch_data_t identity=dispatch_data_create(label,sizeof(label)-1,NULL,DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        sec_protocol_options_add_pre_shared_key(tls,secret,identity);
    },^(nw_protocol_options_t tcp){nw_tcp_options_set_no_delay(tcp,true);});
    return p;
}
@interface TV103Operation:NSObject
@property(nonatomic,strong) dispatch_semaphore_t signal;
@property(nonatomic,strong) NSMutableData *data;
@property(nonatomic) BOOL ok,eof;
@end
@implementation TV103Operation
- (instancetype)init{if((self=[super init])){_signal=dispatch_semaphore_create(0);_data=[NSMutableData data];}return self;}
@end
@interface TV103TLS:NSObject
@property(nonatomic,strong) nw_connection_t connection;
@property(nonatomic,strong) dispatch_queue_t queue;
@property(nonatomic,strong) dispatch_semaphore_t changed;
@property(atomic) nw_connection_state_t state;
@property(nonatomic,copy) BOOL (^cancelled)(void);
@property(atomic,copy) NSString *failure;
- (instancetype)initWithConnection:(nw_connection_t)c cancelled:(BOOL (^)(void))cancelled;
- (BOOL)ready:(int64_t)deadline;
- (BOOL)read:(void *)out length:(size_t)length deadline:(int64_t)deadline;
- (BOOL)write:(const void *)bytes length:(size_t)length deadline:(int64_t)deadline;
- (BOOL)finish:(int64_t)deadline;
- (void)close;
@end
static BOOL tv103Wait(dispatch_semaphore_t signal,int64_t deadline,BOOL (^cancelled)(void)){
    for(;;){
        if(cancelled&&cancelled())return NO;
        int64_t left=deadline-tv102Milliseconds();if(left<=0)return NO;
        if(dispatch_semaphore_wait(signal,dispatch_time(DISPATCH_TIME_NOW,MIN(left,100)*NSEC_PER_MSEC))==0)
            return !(cancelled&&cancelled());
    }
}
@implementation TV103TLS
- (instancetype)initWithConnection:(nw_connection_t)c cancelled:(BOOL (^)(void))cancelled{
    if((self=[super init])){
        _connection=c;_cancelled=[cancelled copy];_queue=dispatch_queue_create("vn.phai.tv103.network",DISPATCH_QUEUE_SERIAL);
        _changed=dispatch_semaphore_create(0);_state=nw_connection_state_invalid;
        __weak TV103TLS *weak=self;
        nw_connection_set_queue(c,_queue);
        nw_connection_set_state_changed_handler(c,^(nw_connection_state_t state,nw_error_t error){
            TV103TLS *me=weak;if(!me)return;
            me.state=state;
            if(error)me.failure=[NSString stringWithFormat:@"tls-state-%d-error-%d",(int)state,nw_error_get_error_code(error)];
            dispatch_semaphore_signal(me.changed);
        });
        nw_connection_start(c);
    }return self;
}
- (BOOL)ready:(int64_t)deadline{
    while(self.state!=nw_connection_state_ready){
        if(self.state==nw_connection_state_failed||self.state==nw_connection_state_cancelled||
            !tv103Wait(self.changed,deadline,self.cancelled)){[self close];return NO;}
    }
    nw_protocol_definition_t definition=nw_protocol_copy_tls_definition();
    nw_protocol_metadata_t metadata=nw_connection_copy_protocol_metadata(self.connection,definition);
    if(!metadata){[self close];return NO;}
    sec_protocol_metadata_t tls=nw_tls_copy_sec_protocol_metadata(metadata);
    BOOL ok=sec_protocol_metadata_get_negotiated_tls_protocol_version(tls)==(tls_protocol_version_t)0x0303&&
        sec_protocol_metadata_get_negotiated_tls_ciphersuite(tls)==(tls_ciphersuite_t)0x00a8;
    if(!ok){self.failure=@"tls-profile-mismatch";[self close];}return ok;
}
- (BOOL)read:(void *)out length:(size_t)length deadline:(int64_t)deadline{
    if((self.cancelled&&self.cancelled())||length>TV101_MAX_AU+24U)return NO;
    size_t done=0;
    while(done<length){
        TV103Operation *op=[TV103Operation new];
        uint32_t want=(uint32_t)MIN(length-done,65536);
        nw_connection_receive(self.connection,1,want,^(dispatch_data_t content,nw_content_context_t context,bool complete,nw_error_t error){
            if(content)dispatch_data_apply(content,^bool(dispatch_data_t region,size_t offset,const void *bytes,size_t n){[op.data appendBytes:bytes length:n];return true;});
            op.eof=complete;op.ok=!error;dispatch_semaphore_signal(op.signal);
        });
        if(!tv103Wait(op.signal,deadline,self.cancelled)||!op.ok||!op.data.length||op.data.length>length-done){[self close];return NO;}
        memcpy((uint8_t *)out+done,op.data.bytes,op.data.length);done+=op.data.length;
        if(op.eof&&done!=length){[self close];return NO;}
    }return YES;
}
- (BOOL)write:(const void *)bytes length:(size_t)length deadline:(int64_t)deadline{
    if((self.cancelled&&self.cancelled())||length>TV101_MAX_AU+24U)return NO;
    TV103Operation *op=[TV103Operation new];NSData *copy=[NSData dataWithBytes:bytes length:length];
    dispatch_data_t data=dispatch_data_create(copy.bytes,copy.length,self.queue,^{(void)copy;});
    nw_connection_send(self.connection,data,NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT,true,^(nw_error_t error){op.ok=!error;dispatch_semaphore_signal(op.signal);});
    if(!tv103Wait(op.signal,deadline,self.cancelled)||!op.ok){[self close];return NO;}return YES;
}
- (BOOL)finish:(int64_t)deadline{
    TV103Operation *op=[TV103Operation new];
    nw_connection_send(self.connection,NULL,NW_CONNECTION_FINAL_MESSAGE_CONTEXT,true,^(nw_error_t error){op.ok=!error;dispatch_semaphore_signal(op.signal);});
    if(!tv103Wait(op.signal,deadline,self.cancelled)||!op.ok){[self close];return NO;}return YES;
}
- (void)close{if(_connection)nw_connection_cancel(_connection);}
- (void)dealloc{[self close];}
@end
@interface TV103Listener:NSObject
@property(nonatomic,strong) nw_listener_t listener;
@property(nonatomic,strong) dispatch_queue_t queue;
@property(nonatomic,strong) dispatch_semaphore_t changed;
@property(nonatomic,strong) nw_connection_t pending;
@property(atomic) nw_listener_state_t state;
@property(atomic) BOOL closed;
@property(nonatomic) uint16_t port;
- (instancetype)initWithPort:(uint16_t)port key:(NSData *)key;
- (TV103TLS *)accept:(int64_t)deadline cancelled:(BOOL (^)(void))cancelled;
- (BOOL)ready:(int64_t)deadline cancelled:(BOOL (^)(void))cancelled;
- (void)close;
@end
@implementation TV103Listener
- (instancetype)initWithPort:(uint16_t)port key:(NSData *)key{
    if((self=[super init])){
        _queue=dispatch_queue_create("vn.phai.tv103.listener",DISPATCH_QUEUE_SERIAL);_changed=dispatch_semaphore_create(0);
        nw_parameters_t p=tv103Parameters(key);if(!p)return nil;
        char text[6];snprintf(text,sizeof(text),"%u",port);
        nw_endpoint_t local=nw_endpoint_create_host("0.0.0.0",text);
        nw_parameters_set_local_endpoint(p,local);
        _listener=nw_listener_create(p);if(!_listener)return nil;
        __weak TV103Listener *weak=self;
        nw_listener_set_queue(_listener,_queue);
        nw_listener_set_state_changed_handler(_listener,^(nw_listener_state_t state,nw_error_t error){
            TV103Listener *me=weak;if(!me||me.closed)return;me.state=state;
            if(state==nw_listener_state_ready)me.port=nw_listener_get_port(me.listener);
            dispatch_semaphore_signal(me.changed);
        });
        nw_listener_set_new_connection_handler(_listener,^(nw_connection_t connection){
            TV103Listener *me=weak;if(!me){nw_connection_cancel(connection);return;}
            @synchronized(me){if(me.closed||me.pending||me.state!=nw_listener_state_ready){nw_connection_cancel(connection);return;}me.pending=connection;}
            dispatch_semaphore_signal(me.changed);
        });
        nw_listener_start(_listener);
    }return self;
}
- (BOOL)ready:(int64_t)deadline cancelled:(BOOL (^)(void))cancelled{
    while(self.state!=nw_listener_state_ready){
        if(self.state==nw_listener_state_failed||self.state==nw_listener_state_cancelled||!tv103Wait(self.changed,deadline,cancelled)){[self close];return NO;}
    }return YES;
}
- (TV103TLS *)accept:(int64_t)deadline cancelled:(BOOL (^)(void))cancelled{
    while(tv102Milliseconds()<deadline&&!(cancelled&&cancelled())){
        nw_connection_t c=nil;
        @synchronized(self){c=self.pending;self.pending=nil;}
        if(c)return [[TV103TLS alloc]initWithConnection:c cancelled:cancelled];
        if(self.state!=nw_listener_state_ready||!tv103Wait(self.changed,deadline,cancelled))break;
    }return nil;
}
- (void)close{
    self.closed=YES;self.state=nw_listener_state_cancelled;
    if(_listener)nw_listener_cancel(_listener);
    @synchronized(self){if(_pending){nw_connection_cancel(_pending);_pending=nil;}}
}
- (void)dealloc{[self close];}
@end
static int tv103IO(void *context,void *out,const void *in,size_t length,int64_t deadline){
    TV103TLS *tls=(__bridge TV103TLS *)context;
    return in?[tls write:in length:length deadline:deadline]:[tls read:out length:length deadline:deadline];
}
static TV103TLS *tv103Connect(NSString *host,uint16_t port,NSData *key,BOOL (^cancelled)(void)){
    struct sockaddr_in address;if(!tv102IPv4(host.UTF8String,port,&address)||!key)return nil;
    char p[6];snprintf(p,sizeof(p),"%u",port);
    nw_connection_t c=nw_connection_create(nw_endpoint_create_host(host.UTF8String,p),tv103Parameters(key));
    return c?[[TV103TLS alloc]initWithConnection:c cancelled:cancelled]:nil;
}
