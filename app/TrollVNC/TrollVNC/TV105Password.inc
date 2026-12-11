// SPDX-License-Identifier: GPL-2.0-only
#import <Foundation/Foundation.h>
#import <CommonCrypto/CommonKeyDerivation.h>
#import <CommonCrypto/CommonCryptoError.h>

static NSData *tv105PasswordKey(NSString *password) {
    NSData *text = [password dataUsingEncoding:NSUTF8StringEncoding];
    if (text.length < 16 || text.length > 128 ||
        [password rangeOfCharacterFromSet:NSCharacterSet.controlCharacterSet].location != NSNotFound) {
        return nil;
    }
    // Both endpoints use the same public, protocol-specific salt. The password
    // should be unique to this service. Only the derived key is stored on A11.
    static const uint8_t salt[] = "TrollVNC Live RFB50 PSK v1";
    uint8_t result[32];
    int status = CCKeyDerivationPBKDF(kCCPBKDF2, text.bytes, text.length,
        salt, sizeof(salt)-1, kCCPRFHmacAlgSHA256, 300000, result, sizeof(result));
    return status == kCCSuccess ? [NSData dataWithBytes:result length:sizeof(result)] : nil;
}
