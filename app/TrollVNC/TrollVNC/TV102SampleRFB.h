// SPDX-License-Identifier: GPL-2.0-only
// RFB 3.8 subset for a read-only, fixed synthetic sample. No capture or input APIs.
#ifndef TV102_SAMPLE_RFB_H
#define TV102_SAMPLE_RFB_H
#include "TV101OpenH264.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TV102_UPDATES 122
#define TV102_NAME_PREFIX "TrollVNC-Sample50/"
#define TV104_NAME_PREFIX "TrollVNC-Encode50/"
#define TV105_NAME_PREFIX "TrollVNC-LiveAV50/"
#define TV105_CASE "TVNC-LIVE50-001"
#define TV102_ID_BYTES 36
#define TV102_NAME_BYTES (sizeof(TV102_NAME_PREFIX)-1+TV102_ID_BYTES)

typedef int (*TV102Cancel)(void *);
typedef int (*TV102Auth)(void *, const uint8_t challenge[16], uint8_t response[16]);
typedef int (*TV102IO)(void *,void *,const void *,size_t,int64_t);
typedef struct { int fd; TV102Cancel cancelled; void *context; TV102IO io; void *ioContext; int runtime; int live; } TV102Socket;

static inline int64_t tv102Milliseconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static inline int tv102Cancelled(TV102Socket s) { return s.cancelled && s.cancelled(s.context); }
static inline int tv102Wait(TV102Socket s, short events, int64_t deadline) {
    while (!tv102Cancelled(s)) {
        int64_t remaining=deadline-tv102Milliseconds();
        if (remaining<=0) { errno=ETIMEDOUT; return 0; }
        struct pollfd p={.fd=s.fd,.events=events};
        int result=poll(&p,1,(int)(remaining>100?100:remaining));
        if (result>0) {
            if (p.revents&(events|POLLERR|POLLHUP)) return 1;
            errno=EBADF; return 0;
        }
        if (result<0 && errno!=EINTR) return 0;
    }
    errno=ECANCELED; return 0;
}
static inline int tv102Nonblocking(int fd) {
    int flags=fcntl(fd,F_GETFL,0);
    int yes=1;
    if (setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&yes,sizeof(yes))<0) return 0;
#ifdef SO_NOSIGPIPE
    if (setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes))<0) return 0;
#endif
    return flags>=0 && fcntl(fd,F_SETFL,flags|O_NONBLOCK)==0;
}
static inline int tv102SocketIO(TV102Socket s, void *out, const void *in, size_t bytes, int64_t deadline) {
    if(s.io)return s.io(s.ioContext,out,in,bytes,deadline);
    size_t done=0;
    int sendFlags=0;
#ifdef MSG_NOSIGNAL
    sendFlags=MSG_NOSIGNAL;
#endif
    while (done<bytes) {
        if (!tv102Wait(s,in?POLLOUT:POLLIN,deadline)) return 0;
        ssize_t n=in?send(s.fd,(const uint8_t *)in+done,bytes-done,sendFlags):recv(s.fd,(uint8_t *)out+done,bytes-done,0);
        if (n>0) done+=(size_t)n;
        else if (n==0) { errno=ECONNRESET; return 0; }
        else if (errno!=EINTR && errno!=EAGAIN && errno!=EWOULDBLOCK) return 0;
    }
    return 1;
}
static inline int tv102Read(TV102Socket s,void *out,size_t n,int64_t deadline) { return tv102SocketIO(s,out,NULL,n,deadline); }
static inline int tv102Write(TV102Socket s,const void *in,size_t n,int64_t deadline) { return tv102SocketIO(s,NULL,in,n,deadline); }
static inline int tv102IPv4(const char *ip, uint16_t port, struct sockaddr_in *address) {
    memset(address,0,sizeof(*address));
    address->sin_family=AF_INET;
    address->sin_port=htons(port);
#ifdef __APPLE__
    address->sin_len=sizeof(*address);
#endif
    return ip && inet_pton(AF_INET,ip,&address->sin_addr)==1;
}
static inline int tv102Connect(TV102Socket s, const char *ip, uint16_t port) {
    struct sockaddr_in address;
    if (!tv102IPv4(ip,port,&address)) { errno=EINVAL; return 0; }
    if (connect(s.fd,(const struct sockaddr *)&address,sizeof(address))==0) return 1;
    if (errno!=EINPROGRESS || !tv102Wait(s,POLLOUT,tv102Milliseconds()+5000)) return 0;
    int error=0;
    socklen_t length=sizeof(error);
    if (getsockopt(s.fd,SOL_SOCKET,SO_ERROR,&error,&length)<0) return 0;
    if (error) { errno=error; return 0; }
    return 1;
}
static inline int tv102UUID(const char *id) {
    for (size_t i=0;i<TV102_ID_BYTES;i++) {
        char c=id[i];
        if (i==8||i==13||i==18||i==23) { if (c!='-') return 0; }
        else if (!((c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f'))) return 0;
    }
    return id[TV102_ID_BYTES]==0;
}
static inline void tv102VNCKey(const uint8_t *password, size_t length, uint8_t key[8]) {
    memset(key,0,8);
    for (size_t i=0;i<length && i<8;i++) {
        uint8_t byte=password[i];
        byte=(uint8_t)((byte>>4)|(byte<<4));
        byte=(uint8_t)(((byte&0xcc)>>2)|((byte&0x33)<<2));
        key[i]=(uint8_t)(((byte&0xaa)>>1)|((byte&0x55)<<1));
    }
}
// Pixel format is 32bpp true color. Encoding 50 supplies its own compressed pixels.
static const uint8_t tv102Init[24]={2,116,4,92,32,24,0,1,0,255,0,255,0,255,16,8,0,0,0,0,0,0,0,TV102_NAME_BYTES};
static const char tv102Version[]="RFB 003.008\n";

static inline const char *tv102ServerHandshake(TV102Socket s,const char *id,const uint8_t challenge[16],TV102Auth auth,void *authContext) {
    int64_t deadline=tv102Milliseconds()+5000;
    uint8_t input[16]; const uint8_t security[]={1,2};
    if ((s.runtime || s.live) && !s.io) return "tls-required";
    if (!tv102UUID(id)) return "session-id";
    if (!tv102Write(s,tv102Version,12,deadline) || !tv102Read(s,input,12,deadline)) return "version-io";
    if (memcmp(input,tv102Version,12)) return "version";
    if (!tv102Write(s,security,sizeof(security),deadline)||!tv102Read(s,input,1,deadline)||input[0]!=2) return "security-type";
    uint8_t expected[16];
    if (!auth(authContext,challenge,expected)) return "auth-backend";
    if (!tv102Write(s,challenge,16,deadline)||!tv102Read(s,input,16,deadline)) return "auth-io";
    unsigned difference=0;
    for (size_t i=0;i<sizeof(expected);i++) difference|=expected[i]^input[i];
    const uint8_t rejected[]={0,0,0,1,0,0,0,14,'A','c','c','e','s','s',' ','d','e','n','i','e','d','.'};
    if (difference) { tv102Write(s,rejected,sizeof(rejected),deadline); return "wrong-code"; }
    const uint8_t accepted[4]={0};
    if (!tv102Write(s,accepted,4,deadline)||!tv102Read(s,input,1,deadline)) return "client-init";
    if (!tv102Write(s,tv102Init,sizeof(tv102Init),deadline)||
        !tv102Write(s,s.live?TV105_NAME_PREFIX:s.runtime?TV104_NAME_PREFIX:TV102_NAME_PREFIX,sizeof(TV102_NAME_PREFIX)-1,deadline)||
        !tv102Write(s,id,TV102_ID_BYTES,deadline)) return "server-init";
    uint8_t encodings[4];
    // Our sample viewer sends SetEncodings as its first command. No other commands are accepted.
    if (!tv102Read(s,encodings,4,deadline)) return "encodings-io";
    unsigned count=((unsigned)encodings[2]<<8)|encodings[3];
    if (encodings[0]!=2 || !count || count>32) return "encodings-header";
    int h264=0,fence=0;
    for (unsigned i=0;i<count;i++) {
        if (!tv102Read(s,input,4,deadline)) return "encoding-io";
        h264|=tv101BE32(input)==50;fence|=tv101BE32(input)==(uint32_t)-312;
    }
    if(!h264)return "encoding-50-required";
    if(s.io){
        if(!fence)return "fence-required";
        const uint8_t hello[9]={248,0,0,0,128,0,0,0,0};uint8_t reply[9];
        if(!tv102Write(s,hello,9,deadline)||!tv102Read(s,reply,9,deadline))return "fence-hello-io";
        const uint8_t expected[9]={248,0,0,0,0,0,0,0,0};
        if(memcmp(reply,expected,9))return "fence-hello";
    }
    return NULL;
}
// Keep the sample listener available for bounded retries with the same one-time code.
typedef void (*TV102Rejected)(void *,unsigned,const char *);
static inline const char *tv102AcceptSample(int listener,TV102Socket *peer,const char *id,
                                           TV102Auth auth,void *authContext,
                                           TV102Rejected rejected,void *rejectedContext) {
    TV102Socket waiting=*peer;
    waiting.fd=listener;
    int64_t deadline=tv102Milliseconds()+60000;
    for(unsigned attempt=1;attempt<=5;attempt++) {
        if(!tv102Wait(waiting,POLLIN,deadline))return "waiting-for-receiver";
        peer->fd=accept(listener,NULL,NULL);
        if(peer->fd<0)return "accept";
        if(!tv102Nonblocking(peer->fd)) {close(peer->fd);peer->fd=-1;return "socket";}
        uint8_t challenge[16];
        // The application supplies secure random bytes through this platform implementation.
#ifdef __APPLE__
        arc4random_buf(challenge,sizeof(challenge));
#else
        FILE *random=fopen("/dev/urandom","rb");
        int ok=random&&fread(challenge,1,sizeof(challenge),random)==sizeof(challenge);
        if(random)fclose(random);
        if(!ok){close(peer->fd);peer->fd=-1;return "random";}
#endif
        const char *error=tv102ServerHandshake(*peer,id,challenge,auth,authContext);
        if(!error)return NULL;
        close(peer->fd);peer->fd=-1;
        if(rejected)rejected(rejectedContext,attempt,error);
        if(tv102Cancelled(*peer))return "cancelled";
    }
    return "attempt-limit";
}
static inline const char *tv102ClientHandshake(TV102Socket s,char id[TV102_ID_BYTES+1],TV102Auth auth,void *authContext) {
    int64_t deadline=tv102Milliseconds()+5000;
    uint8_t input[24];
    if (!tv102Read(s,input,12,deadline)||memcmp(input,tv102Version,12)||!tv102Write(s,tv102Version,12,deadline)) return "version";
    if (!tv102Read(s,input,1,deadline)||!input[0]||input[0]>24) return "security-types";
    unsigned types=input[0];
    if (!tv102Read(s,input,types,deadline)||!memchr(input,2,types)) return "vnc-auth-required";
    const uint8_t security=2;
    uint8_t response[16];
    if (!tv102Write(s,&security,1,deadline)||!tv102Read(s,input,16,deadline)||!auth(authContext,input,response)||
        !tv102Write(s,response,16,deadline)||!tv102Read(s,input,4,deadline)) return "auth-io";
    if (tv101BE32(input)!=0) return "wrong-code";
    const uint8_t shared=1;
    if (!tv102Write(s,&shared,1,deadline)||!tv102Read(s,input,24,deadline)||
        memcmp(input,tv102Init,4)||tv101BE32(input+20)!=TV102_NAME_BYTES) return "not-sample-server";
    char name[TV102_NAME_BYTES+1]={0};
    if (!tv102Read(s,name,TV102_NAME_BYTES,deadline)||memcmp(name,s.live?TV105_NAME_PREFIX:s.runtime?TV104_NAME_PREFIX:TV102_NAME_PREFIX,sizeof(TV102_NAME_PREFIX)-1)) return "not-sample-server";
    memcpy(id,name+sizeof(TV102_NAME_PREFIX)-1,TV102_ID_BYTES+1);
    if (!tv102UUID(id)) return "session-id";
    const uint8_t encodings[]={2,0,0,1,0,0,0,50};
    if(!s.io)return tv102Write(s,encodings,sizeof(encodings),deadline)?NULL:"encodings-io";
    const uint8_t secureEncodings[]={2,0,0,2,0,0,0,50,255,255,254,200};
    const uint8_t hello[9]={248,0,0,0,128,0,0,0,0};uint8_t received[9];
    if(!tv102Write(s,secureEncodings,sizeof(secureEncodings),deadline)||!tv102Read(s,received,9,deadline))return "fence-hello-io";
    if(memcmp(hello,received,9))return "fence-hello";
    received[4]=0;
    return tv102Write(s,received,9,deadline)?NULL:"fence-hello-io";
}
static inline int tv102RequestUpdate(TV102Socket s,unsigned update,int64_t deadline) {
    const uint8_t request[]={3,update?1:0,0,0,0,0,2,116,4,92};
    return tv102Write(s,request,sizeof(request),deadline);
}
static inline int tv102ReceiveRequest(TV102Socket s,int64_t deadline) {
    const uint8_t region[]={0,0,0,0,2,116,4,92};
    uint8_t request[10];
    return tv102Read(s,request,sizeof(request),deadline) && request[0]==3 && request[1]<=1 && !memcmp(request+2,region,sizeof(region));
}
#endif
