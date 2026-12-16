// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#import <Foundation/Foundation.h>
#import <Security/Security.h>
static inline SecKeyRef tv128NewKey(NSData **pub) {
    NSDictionary *attributes=@{(__bridge id)kSecAttrKeyType:(__bridge id)kSecAttrKeyTypeECSECPrimeRandom,
                               (__bridge id)kSecAttrKeySizeInBits:@256};
    SecKeyRef priv=SecKeyCreateRandomKey((__bridge CFDictionaryRef)attributes,NULL);
    if (!priv) return NULL;
    SecKeyRef key=SecKeyCopyPublicKey(priv);
    NSData *bytes=key?CFBridgingRelease(SecKeyCopyExternalRepresentation(key,NULL)):nil;
    if (key) CFRelease(key);
    if (bytes.length!=65) { CFRelease(priv); return NULL; }
    *pub=bytes;
    return priv;
}
static inline SecKeyRef tv128Import(NSData *pub) {
    if (pub.length!=65) return NULL;
    NSDictionary *attributes=@{(__bridge id)kSecAttrKeyType:(__bridge id)kSecAttrKeyTypeECSECPrimeRandom,
                               (__bridge id)kSecAttrKeyClass:(__bridge id)kSecAttrKeyClassPublic,
                               (__bridge id)kSecAttrKeySizeInBits:@256};
    return SecKeyCreateWithData((__bridge CFDataRef)pub,(__bridge CFDictionaryRef)attributes,NULL);
}
static inline NSData *tv128Seal(SecKeyRef key, NSData *data) {
    return CFBridgingRelease(SecKeyCreateEncryptedData(key,
        kSecKeyAlgorithmECIESEncryptionStandardVariableIVX963SHA256AESGCM,(__bridge CFDataRef)data,NULL));
}
static inline NSData *tv128Open(SecKeyRef key, NSData *data) {
    return CFBridgingRelease(SecKeyCreateDecryptedData(key,
        kSecKeyAlgorithmECIESEncryptionStandardVariableIVX963SHA256AESGCM,(__bridge CFDataRef)data,NULL));
}
