// SPDX-License-Identifier: GPL-2.0-only
#include "../audio/TV128Wire.h"
#include "../audio/TV128Consent.h"

// Registration is an RFB normal message. The address is always the actual
// authenticated TCP peer. The local ReplayKit picker is still mandatory.
static NSDictionary *tv128Peer;
static TV128Consent tv128Consent;
static NSObject *tv128Lock() {
    static NSObject *lock;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ lock=[NSObject new]; });
    return lock;
}
static void tv128Forget(void) {
    @synchronized(tv128Lock()) {
        tv128Peer=nil;
        tv128Select(&tv128Consent,0,0);
    }
}
static rfbBool tv128RegisterPeer(rfbClientPtr cl, void *, const rfbClientToServerMsg *msg) {
    if (msg->type!=TV128Register) return FALSE;
    @autoreleasepool {
        uint8_t offer[TV128OfferSize]={TV128Register};
        if (rfbReadExact(cl,(char *)offer+1,sizeof(offer)-1)<=0) {
            rfbCloseClient(cl);
            return TRUE;
        }
        const uint16_t port=tv128OfferPort(offer);
        TVClientState *st=tvGetClientState(cl);
        struct sockaddr_storage addr={};
        socklen_t len=sizeof(addr);
        struct in_addr ip={};
        char host[INET_ADDRSTRLEN];
        if (!st || !st->lanPasswordOK || !port || cl->reverseConnection ||
            !tvLANSocketOnWiFi(cl->sock) || getpeername(cl->sock,(struct sockaddr *)&addr,&len) ||
            !tvLANAddress((const struct sockaddr *)&addr,&ip) || !inet_ntop(AF_INET,&ip,host,sizeof(host))) {
            TVLog(@"V10.28 TVA1 phase=refused | Cần một Receiver có mật khẩu trên Wi-Fi nội bộ.");
            return TRUE;
        }
        @synchronized(tv128Lock()) {
            if (gAttachedViewers.load()!=1 || tv128Peer) return TRUE;
            tv128Peer=@{@"id":NSUUID.UUID.UUIDString, @"host":[NSString stringWithUTF8String:host],
                @"port":@(port), @"key":[[NSData dataWithBytes:offer+7 length:65] base64EncodedStringWithOptions:0],
                @"token":[[NSData dataWithBytes:offer+72 length:16] base64EncodedStringWithOptions:0]};
            tv128Select(&tv128Consent,0,0);
        }
        TVLog(@"V10.28 TVA1 client=%s phase=registered | Chỉ A11. Chờ chủ máy chọn phát âm thanh.",st->clientId8);
        return TRUE;
    }
}
static rfbProtocolExtension tv128Extension = { .handleMessage=tv128RegisterPeer };

// Loopback only, using the existing app control channel. A generation is
// required for commands so a previous picker cannot authorize a reconnect.
static NSData *tv128Reply(NSString *cmd) {
    @synchronized(tv128Lock()) {
        if (tv128Peer && gAttachedViewers.load()==1) {
            uint64_t now=tvLANNow();
            tv128Authorized(&tv128Consent,now);
            BOOL local=tv128LocalTap(tv128RemoteAt.load(),now);
            NSString *session=tv128Peer[@"id"];
            NSArray<NSString *> *parts=[cmd componentsSeparatedByString:@" "];
            if (parts.count==3 && [session isEqual:parts[1]]) {
                NSString *arg=parts[2];
                if ([arg isEqual:@"0"] || [arg isEqual:@"1"] || [arg isEqual:@"2"]) {
                    if (!arg.intValue || local) {
                        tv128Select(&tv128Consent,arg.intValue,now);
                        TVLog(@"V10.28 TVA1 phase=mode selected=%u",tv128Consent.mode);
                    }
                } else if ([arg isEqual:@"live"]) {
                    tv128Live(&tv128Consent,now);
                } else if ([arg isEqual:@"end"]) {
                    tv128Select(&tv128Consent,0,0);
                    TVLog(@"V10.28 TVA1 phase=ended");
                }
            }
            NSMutableDictionary *result=[tv128Peer mutableCopy];
            result[@"mode"]=@(tv128Consent.mode);
            result[@"local"]=@(local);
            result[@"live"]=@(tv128Consent.heartbeat!=0);
            return [NSJSONSerialization dataWithJSONObject:result options:0 error:NULL];
        }
        return [@"{}" dataUsingEncoding:NSUTF8StringEncoding];
    }
}
