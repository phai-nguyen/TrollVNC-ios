// SPDX-License-Identifier: GPL-2.0-only
#import "../audio/TV128Crypto.h"
#import "../audio/TV128Wire.h"
#include <assert.h>
int main(void) {
    @autoreleasepool {
        NSData *pub=nil;
        SecKeyRef priv=tv128NewKey(&pub);
        assert(priv && pub.length==65);
        SecKeyRef sendKey=tv128Import(pub);
        assert(sendKey);
        uint8_t bytes[TV128PacketSize],token[16]={1};
        tv128Pack(bytes,token,2,100,NULL);
        NSData *data=[NSData dataWithBytes:bytes length:sizeof(bytes)];
        NSMutableData *box=[tv128Seal(sendKey,data) mutableCopy];
        assert(box.length>sizeof(bytes) && box.length<=1200);
        assert([tv128Open(priv,box) isEqual:data]);
        ((uint8_t *)box.mutableBytes)[128]^=1;
        assert(tv128Open(priv,box)==nil);
        CFRelease(priv);
        CFRelease(sendKey);
        puts("PASS TVA1 P-256 key export, packet encryption, decryption, tamper detection");
    }
}
