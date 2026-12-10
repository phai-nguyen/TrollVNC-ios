// SPDX-License-Identifier: GPL-2.0-only
#include "TV102SampleRFB.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#ifdef __APPLE__
#include "TV102SampleAuth.inc"
#else
#include <openssl/des.h>
static int tv102AuthResponse(void *context,const uint8_t challenge[16],uint8_t result[16]) {
    DES_cblock key,input,output;
    DES_key_schedule schedule;
    tv102VNCKey(context,8,key);
    DES_set_key_unchecked(&key,&schedule);
    for(unsigned i=0;i<16;i+=8){
        memcpy(input,challenge+i,8);
        DES_ecb_encrypt(&input,&output,&schedule,DES_ENCRYPT);
        memcpy(result+i,output,8);
    }
    return 1;
}
#endif

static const char token[]="AB012345-B012-C012-D012-0123456789AB";
static char code[]="01234567";
static uint8_t *fixture;
static size_t fixtureLength;
static unsigned framesSent;
static const char *serverResult;

static void *serve(void *ptr) {
    int listener=*(int *)ptr;
    int fd=accept(listener,NULL,NULL);
    assert(fd>=0&&tv102Nonblocking(fd));
    TV102Socket peer={.fd=fd};
    const uint8_t challenge[]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    serverResult=tv102ServerHandshake(peer,token,challenge,tv102AuthResponse,code);
    framesSent=0;
    if(!serverResult){
        size_t pos=0,start;
        TV101Rect rect;
        int64_t end=tv102Milliseconds()+5000;
        do{
            start=pos;
            if(tv101ReadUpdate(fixture,fixtureLength,&pos,&rect)!=1)break;
            if(!tv102ReceiveRequest(peer,end)){serverResult="request-rejected-or-closed";break;}
            // Deliberately split the 24-byte header across writes and the payload across reads.
            if(!tv102Write(peer,fixture+start,5,end)||!tv102Write(peer,fixture+start+5,19,end)||
               !tv102Write(peer,fixture+start+24,pos-start-24,end)){serverResult="write-closed";break;}
            framesSent+=rect.length>0;
        }while(pos<fixtureLength);
    }
    close(fd);
    return NULL;
}

static unsigned rejectedAttempts;
static void rejected(void *context,unsigned attempt,const char *error) {
    (void)context;
    assert(attempt==1&&!strcmp(error,"wrong-code"));
    rejectedAttempts++;
}
static void *retryServer(void *context) {
    int listener=*(int *)context;
    TV102Socket peer={.fd=-1};
    const char *error=tv102AcceptSample(listener,&peer,token,tv102AuthResponse,code,rejected,NULL);
    assert(!error&&peer.fd>=0);
    close(peer.fd);
    return NULL;
}
static void retryAuthentication(uint16_t port,int listener) {
    pthread_t worker;
    assert(pthread_create(&worker,NULL,retryServer,&listener)==0);
    for(unsigned attempt=0;attempt<2;attempt++) {
        TV102Socket client={.fd=socket(AF_INET,SOCK_STREAM,0)};
        assert(client.fd>=0&&tv102Nonblocking(client.fd));
        assert(tv102Connect(client,"127.0.0.1",port));
        char id[TV102_ID_BYTES+1]={0};
        const char *error=tv102ClientHandshake(client,id,tv102AuthResponse,attempt?code:(void *)"76543210");
        if(attempt)assert(!error&&!strcmp(id,token));
        else assert(error&&!strcmp(error,"wrong-code"));
        close(client.fd);
    }
    assert(pthread_join(worker,NULL)==0&&rejectedAttempts==1);
}

static void run(uint16_t port,int listener,unsigned scenario) {
    pthread_t thread;
    assert(pthread_create(&thread,NULL,serve,&listener)==0);
    TV102Socket client={.fd=socket(AF_INET,SOCK_STREAM,0)};
    assert(client.fd>=0&&tv102Nonblocking(client.fd));
    assert(tv102Connect(client,"127.0.0.1",port));
    char broken[]="76543210";
    char sessionID[TV102_ID_BYTES+1]={0};
    const char *error=tv102ClientHandshake(client,sessionID,tv102AuthResponse,scenario==1?broken:code);
    int64_t end=tv102Milliseconds()+5000;
    if(scenario==1)assert(error&&!strcmp(error,"wrong-code"));
    else {
        assert(!error&&!strcmp(token,sessionID));
        if(scenario==2){
            // PointerEvent followed by another small message must not be treated as a request.
            const uint8_t input[]={5,1,0,1,0,1,0,0,0,0};
            assert(tv102Write(client,input,sizeof(input),end));
        } else {
            size_t pos=0;
            unsigned updates=0,frames=0;
            uint8_t *wire=malloc(fixtureLength);
            assert(wire);
            while(pos<fixtureLength){
                assert(tv102RequestUpdate(client,updates,end));
                assert(tv102Read(client,wire+pos,24,end));
                size_t n=tv101BE32(wire+pos+16);
                assert(n<=fixtureLength-pos-24&&tv102Read(client,wire+pos+24,n,end));
                TV101Rect rect;
                assert(tv101ReadUpdate(wire,pos+24+n,&pos,&rect)==1);
                updates++;frames+=rect.length>0;
                if(scenario==3&&frames==1)break;
            }
            if(!scenario)assert(updates==TV102_UPDATES&&frames==120&&pos==fixtureLength&&!memcmp(wire,fixture,fixtureLength));
            free(wire);
        }
    }
    close(client.fd);
    assert(pthread_join(thread,NULL)==0);
    if(!scenario)assert(!serverResult&&framesSent==120);
    else if(scenario==1)assert(serverResult&&!strcmp(serverResult,"wrong-code")&&framesSent==0);
    else if(scenario==2)assert(serverResult&&!strcmp(serverResult,"request-rejected-or-closed")&&framesSent==0);
    else assert(serverResult&&!strcmp(serverResult,"request-rejected-or-closed")&&framesSent==1);
}

int main(int argc,char **argv) {
    assert(argc==2);
    FILE *file=fopen(argv[1],"rb");assert(file);
    assert(fseek(file,0,SEEK_END)==0);
    long length=ftell(file);assert(length>24&&length<TV101_MAX_BYTES);
    fixtureLength=(size_t)length;
    rewind(file);fixture=malloc(fixtureLength);assert(fixture);
    assert(fread(fixture,1,fixtureLength,file)==fixtureLength);fclose(file);
#ifdef __APPLE__
    assert(tv102SampleCode(code)&&!tv102SampleCode("short"));
#endif
    uint8_t key[8];
    tv102VNCKey((const uint8_t *)code,8,key);
    assert(!memcmp(key,(uint8_t[]){0x0c,0x8c,0x4c,0xcc,0x2c,0xac,0x6c,0xec},8));
    int listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);
    struct sockaddr_in address;
    assert(tv102IPv4("127.0.0.1",0,&address));
    assert(bind(listener,(const struct sockaddr *)&address,sizeof(address))==0&&listen(listener,1)==0);
    socklen_t size=sizeof(address);
    assert(getsockname(listener,(struct sockaddr *)&address,&size)==0);
    uint16_t port=ntohs(address.sin_port);
    run(port,listener,0);run(port,listener,1);run(port,listener,2);run(port,listener,3);run(port,listener,0);
    retryAuthentication(port,listener);
    close(listener);free(fixture);
    puts("RFB50 loopback PASS: 120/120 twice, exact bytes, split writes, wrong code, input rejection, disconnect/reconnect, wrong-code retry with same listener/code");
    return 0;
}
