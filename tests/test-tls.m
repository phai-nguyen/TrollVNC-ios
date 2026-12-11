// SPDX-License-Identifier: GPL-2.0-only
#import <Foundation/Foundation.h>
#import "TV102SampleAuth.inc"
#import "TV103TLS.inc"
#import "TV103Finish.h"
#import "TV104Wire.h"
#import "TV105Password.inc"
#import <CommonCrypto/CommonDigest.h>
#include <assert.h>
static const char *sid="C56A3D6A-466A-446A-A15C-A54790FFF34E";
static TV103TLS *connectTo(TV103Listener *l,NSData *key){return tv103Connect(@"127.0.0.1",l.port,key,^BOOL{return NO;});}
static void fixtureSession(NSData *fixture,BOOL split){
    NSData *key=tv103Key(tv103NewPassword());assert(key.length==32);
    TV103Listener *l=[[TV103Listener alloc]initWithPort:0 key:key];assert(l);
    assert([l ready:tv102Milliseconds()+5000 cancelled:nil]);
    dispatch_semaphore_t finished=dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{@autoreleasepool{
        TV103TLS *s=[l accept:tv102Milliseconds()+5000 cancelled:nil];assert(s&&[s ready:tv102Milliseconds()+5000]);
        TV102Socket wire={.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)s};
        uint8_t challenge[16];arc4random_buf(challenge,16);NSString *code=tv103InnerCode(key);
        assert(!tv102ServerHandshake(wire,sid,challenge,tv102AuthResponse,(void *)code.UTF8String));
        size_t offset=0;unsigned updates=0;
        while(offset<fixture.length){size_t start=offset;TV101Rect r;assert(tv101ReadUpdate(fixture.bytes,fixture.length,&offset,&r)==1);
            assert(tv102ReceiveRequest(wire,tv102Milliseconds()+5000));
            const uint8_t *bytes=(const uint8_t *)fixture.bytes+start;size_t count=offset-start;
            if(split){assert(tv102Write(wire,bytes,1,tv102Milliseconds()+5000));bytes++;count--;}
            assert(tv102Write(wire,bytes,count,tv102Milliseconds()+5000));updates++;
        }
        assert(updates==122);assert(tv103FinishServer(wire,tv102Milliseconds()+5000));
        [s close];dispatch_semaphore_signal(finished);
    }});
    TV103TLS *c=connectTo(l,key);assert(c&&[c ready:tv102Milliseconds()+5000]);
    TV102Socket wire={.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)c};char id[37]={0};NSString *code=tv103InnerCode(key);
    assert(!tv102ClientHandshake(wire,id,tv102AuthResponse,(void *)code.UTF8String)&&!strcmp(id,sid));
    size_t offset=0;unsigned updates=0;
    NSMutableData *received=[NSMutableData data];
    while(offset<fixture.length){size_t start=offset;TV101Rect r;assert(tv101ReadUpdate(fixture.bytes,fixture.length,&offset,&r)==1);
        assert(tv102RequestUpdate(wire,updates++,tv102Milliseconds()+5000));
        NSMutableData *packet=[NSMutableData dataWithLength:offset-start];
        assert(tv102Read(wire,packet.mutableBytes,packet.length,tv102Milliseconds()+5000));[received appendData:packet];
    }
    assert([received isEqualToData:fixture]);assert(tv103FinishClient(wire,tv102Milliseconds()+5000));
    assert(tv103Wait(finished,tv102Milliseconds()+5000,nil));[c close];[l close];
}
// End metadata is not trusted merely because TLS delivered it.
static void rejectMalformedEnd(void){
    NSData *key=tv105PasswordKey(@"test-only random passphrase A");TV103Listener *l=[[TV103Listener alloc]initWithPort:0 key:key];
    assert([l ready:tv102Milliseconds()+5000 cancelled:nil]);
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{
        TV103TLS *s=[l accept:tv102Milliseconds()+5000 cancelled:nil];assert(s&&[s ready:tv102Milliseconds()+5000]);
        uint8_t bad[65];tv103End(bad,1);bad[64]^=1;
        assert([s write:bad length:sizeof(bad) deadline:tv102Milliseconds()+5000]);
        uint8_t response[65];assert(![s read:response length:65 deadline:tv102Milliseconds()+5000]);
        [s close];dispatch_semaphore_signal(done);
    });
    TV103TLS *c=connectTo(l,key);assert([c ready:tv102Milliseconds()+5000]);
    TV102Socket wire={.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)c};
    assert(!tv103FinishClient(wire,tv102Milliseconds()+5000));[c close];
    assert(tv103Wait(done,tv102Milliseconds()+5000,nil));[l close];
}
static void runtimeSession(NSData *fixture, BOOL live) {
    NSString *testPassword = @"test-only random passphrase A";
    NSData *key = live ? tv105PasswordKey(testPassword) : tv103Key(tv103NewPassword());
    assert(key.length == 32);
    unsigned target = live ? TV105FramesLimit : TV104Frames;
    if (live) {
        NSMutableData *repeated = [NSMutableData data];
        for (unsigned i = 0; i < target / TV104Frames; i++) [repeated appendData:fixture];
        fixture = repeated;
    }
    TV103Listener *listener = [[TV103Listener alloc] initWithPort:0 key:key];
    assert([listener ready:tv102Milliseconds()+5000 cancelled:nil]);
    dispatch_semaphore_t finished = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        TV103TLS *server = [listener accept:tv102Milliseconds()+5000 cancelled:nil];
        assert(server && [server ready:tv102Milliseconds()+5000]);
        TV102Socket wire = {.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)server,.runtime=1,.live=live};
        NSString *code = tv103InnerCode(key);
        uint8_t challenge[16];
        arc4random_buf(challenge,sizeof(challenge));
        assert(!tv102ServerHandshake(wire,sid,challenge,tv102AuthResponse,(void *)code.UTF8String));
        size_t offset = 0;
        unsigned frames = 0;
        uint64_t bytes = 0;
        CC_SHA256_CTX hash;
        CC_SHA256_Init(&hash);
        while (offset < fixture.length) {
            TV101Rect rect;
            assert(tv101ReadUpdate(fixture.bytes,fixture.length,&offset,&rect)==1);
            if (!rect.length) continue;
            uint8_t header[TV104HeaderBytes];
            unsigned flags = frames == 0 ? 2 : frames == target/2 ? 1 : 0;
            tv104WriteHeader(header,(uint32_t)rect.length,flags);
            int64_t deadline = tv102Milliseconds()+5000;
            assert(tv102ReceiveRequest(wire,deadline));
            assert(tv102Write(wire,header,3,deadline));
            assert(tv102Write(wire,header+3,sizeof(header)-3,deadline));
            assert(tv102Write(wire,rect.data,rect.length,deadline));
            frames++;
            bytes += rect.length;
            CC_SHA256_Update(&hash,rect.data,(CC_LONG)rect.length);
        }
        uint8_t digest[TV104DigestBytes];
        CC_SHA256_Final(digest,&hash);
        assert(tv104Finish(wire,1,frames,bytes,digest,tv102Milliseconds()+5000));
        [server close];
        dispatch_semaphore_signal(finished);
    });
    NSData *receiverKey = live ? tv105PasswordKey(testPassword) : key;
    TV103TLS *client = connectTo(listener,receiverKey);
    assert(client && [client ready:tv102Milliseconds()+5000]);
    TV102Socket wire = {.fd=-1,.io=tv103IO,.ioContext=(__bridge void *)client,.runtime=1,.live=live};
    char id[37] = {0};
    NSString *code = tv103InnerCode(key);
    assert(!tv102ClientHandshake(wire,id,tv102AuthResponse,(void *)code.UTF8String));
    assert(!strcmp(id,sid));
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    uint64_t bytes = 0;
    for (unsigned i = 0; i < target; i++) {
        uint8_t header[TV104HeaderBytes];
        uint32_t length = 0, flags = 0;
        int64_t deadline = tv102Milliseconds()+5000;
        assert(tv102RequestUpdate(wire,i,deadline));
        assert(tv102Read(wire,header,sizeof(header),deadline));
        assert(tv104ReadHeader(header,&length,&flags));
        NSMutableData *payload = [NSMutableData dataWithLength:length];
        assert(tv102Read(wire,payload.mutableBytes,payload.length,deadline));
        assert(flags == (i == 0 ? 2 : i == target/2 ? 1 : 0));
        CC_SHA256_Update(&hash,payload.bytes,(CC_LONG)payload.length);
        bytes += payload.length;
    }
    uint8_t digest[TV104DigestBytes];
    CC_SHA256_Final(digest,&hash);
    assert(bytes==65370U * (target / TV104Frames));
    assert(tv104Finish(wire,0,target,bytes,digest,tv102Milliseconds()+5000));
    assert(tv103Wait(finished,tv102Milliseconds()+5000,nil));
    [client close];
    [listener close];
}

int main(int argc,char **argv){@autoreleasepool{
    assert(argc==2);NSData *fixture=[NSData dataWithContentsOfFile:@(argv[1])];assert(fixture.length==68298);
    assert(!tv103Key(@"12345678"));assert(!tv103Key([@"g" stringByPaddingToLength:64 withString:@"g" startingAtIndex:0]));
    NSData *key=tv105PasswordKey(@"test-only random passphrase A");TV103Listener *l=[[TV103Listener alloc]initWithPort:0 key:key];assert([l ready:tv102Milliseconds()+5000 cancelled:nil]);
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{
        TV103TLS *s=[l accept:tv102Milliseconds()+5000 cancelled:nil];assert(s);assert(![s ready:tv102Milliseconds()+2500]);[s close];dispatch_semaphore_signal(done);
    });
    TV103TLS *wrong=connectTo(l,tv105PasswordKey(@"test-only random passphrase B"));assert(![wrong ready:tv102Milliseconds()+2500]);[wrong close];
    assert(tv103Wait(done,tv102Milliseconds()+5000,nil));[l close];
    assert(!tv103Wait(dispatch_semaphore_create(0),tv102Milliseconds()+1000,^BOOL{return YES;}));
    rejectMalformedEnd();
    runtimeSession(fixture,NO);
    runtimeSession(fixture,YES);
    puts("V10.5 live profile PASS: password TLS, 600 test payloads, verified end");
    puts("V10.4 wire PASS: runtime profile, split header, 120 variable lengths, reset flags, dynamic END digest");
    for(unsigned i=0;i<3;i++)fixtureSession(fixture,i==1);
    puts("TLS50 HOST PASS wrong-key rejected; 3 x 120 frames; exact bytes; split header; Fence end; reject wrong digest; cancel");
}return 0;}
