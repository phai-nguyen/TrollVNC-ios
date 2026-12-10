// SPDX-License-Identifier: GPL-2.0-only
// Classic VNC challenge/response for a disposable eight-digit sample code.
#import <CommonCrypto/CommonCryptor.h>
#import "TV102SampleRFB.h"

static int tv102SampleCode(const char *code) {
    return code && strlen(code)==8 && strspn(code,"0123456789")==8;
}
static int tv102AuthResponse(void *context,const uint8_t challenge[16],uint8_t response[16]) {
    const uint8_t *code=context;
    uint8_t key[kCCKeySizeDES];
    tv102VNCKey(code,8,key);
    size_t count=0;
    CCCryptorStatus status=CCCrypt(kCCEncrypt,kCCAlgorithmDES,kCCOptionECBMode,key,sizeof(key),NULL,
                                  challenge,16,response,16,&count);
    return status==kCCSuccess && count==16;
}
