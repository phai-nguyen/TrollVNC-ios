// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#import "../app/TrollVNC/TrollVNC/Control.h"
#import <arpa/inet.h>
#import <sys/socket.h>
#import <unistd.h>
#import <errno.h>

static NSDictionary *tv128Control(NSString *command) {
    int fd=socket(AF_INET,SOCK_STREAM,0);
    if (fd<0) return nil;
    @try {
        int one=1;
        struct timeval deadline={0,400000};
        setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof(one));
        setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&deadline,sizeof(deadline));
        setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&deadline,sizeof(deadline));
        struct sockaddr_in a={.sin_len=sizeof(a),.sin_family=AF_INET,
            .sin_port=htons(kTvDefaultCtlPort),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
        if (connect(fd,(struct sockaddr *)&a,sizeof(a))!=0) return nil;
        NSData *cmd=[[command stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
        for (size_t off=0;off<cmd.length;) {
            ssize_t n=send(fd,(const uint8_t *)cmd.bytes+off,cmd.length-off,0);
            if (n<0 && errno==EINTR) continue;
            if (n<=0) return nil;
            off+=n;
        }
        uint8_t reply[1024];
        size_t len=0;
        while (len<sizeof(reply)) {
            ssize_t n=recv(fd,reply+len,sizeof(reply)-len,0);
            if (n<0 && errno==EINTR) continue;
            if (n<0) return nil;
            if (n==0) break;
            len+=n;
        }
        if (!len || len==sizeof(reply)) return nil;
        NSDictionary *d=[NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:reply length:len]
                                                       options:0 error:NULL];
        if (![d isKindOfClass:NSDictionary.class]) return nil;
        if (!d.count) return @{};
        for (NSString *key in @[@"id",@"host",@"key",@"token"])
            if (![d[key] isKindOfClass:NSString.class]) return nil;
        for (NSString *key in @[@"port",@"mode",@"live"])
            if (![d[key] isKindOfClass:NSNumber.class]) return nil;
        return [[NSUUID alloc] initWithUUIDString:d[@"id"]]?d:nil;
    } @finally {
        close(fd);
    }
}
