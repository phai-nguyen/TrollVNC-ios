// SPDX-License-Identifier: GPL-2.0-only
#include "TV101OpenH264.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static int scan(const uint8_t *p,size_t n) {
    TV101Rect r;size_t pos=0;unsigned updates=0,frames=0,controls=0,all=0,one=0,unknown=0;
    int result;
    while((result=tv101ReadUpdate(p,n,&pos,&r))==1) {
        updates++;all+=(r.flags&2)!=0;one+=(r.flags&1)!=0;unknown+=(r.flags&~3U)!=0;
        if(!r.length){controls++;continue;}
        size_t np=0,nb=0;const uint8_t *nal=NULL;int nr,vcl=0,idr=0,sps=0,pps=0;
        while((nr=tv101ReadNAL(r.data,r.length,&np,&nal,&nb))==1) {
            unsigned t=nal[0]&31;vcl|=t==1||t==5;idr|=t==5;sps|=t==7;pps|=t==8;
        }
        if(nr<0||!vcl||((r.flags&3)&&!(idr&&sps&&pps)))return 0;
        frames++;
    }
    return result==0&&updates==122&&frames==120&&controls==2&&all==1&&one==4&&unknown==1;
}
int main(int argc,char **argv) {
    assert(argc==2);FILE *f=fopen(argv[1],"rb");assert(f);
    assert(fseek(f,0,SEEK_END)==0);long length=ftell(f);assert(length>100&&length<TV101_MAX_BYTES);
    rewind(f);size_t n=(size_t)length;uint8_t *p=malloc(n);assert(p);assert(fread(p,1,n,f)==n);fclose(f);
    assert(scan(p,n));
    // Truncation at every byte boundary must never be accepted as the complete case.
    for(size_t i=0;i<n;i++)assert(!scan(p,i));
    TV101Rect r;size_t pos=0;
    assert(tv101ReadUpdate(p,n,&pos,&r)==1&&r.length==0&&(r.flags&2));
    assert(tv101ReadUpdate(p,n,&pos,&r)==1&&r.length==0&&(r.flags&0x80000000U));
    size_t first=pos;assert(tv101ReadUpdate(p,n,&pos,&r)==1&&r.length>0&&(r.flags&1));
    uint8_t old=p[first+16];p[first+16]=0xff;assert(!scan(p,n));p[first+16]=old;
    p[15]=49;assert(!scan(p,n));p[15]=50;
    p[9]=115;assert(!scan(p,n));p[9]=116;
    p[3]=2;assert(!scan(p,n));p[3]=1;
    uint8_t good3[]={0,0,1,0x65,0x80};uint8_t good4[]={0,0,0,1,0x41,0x80,0,0};
    const uint8_t *nal;size_t nb;
    pos=0;assert(tv101ReadNAL(good3,sizeof(good3),&pos,&nal,&nb)==1&&nb==2&&nal[0]==0x65);
    assert(tv101ReadNAL(good3,sizeof(good3),&pos,&nal,&nb)==0);
    pos=0;assert(tv101ReadNAL(good4,sizeof(good4),&pos,&nal,&nb)==1&&nb==2);
    good3[3]=0xe5;pos=0;assert(tv101ReadNAL(good3,sizeof(good3),&pos,&nal,&nb)==-1);
    uint8_t empty[]={0,0,1};pos=0;assert(tv101ReadNAL(empty,sizeof(empty),&pos,&nal,&nb)==-1);
    pos=n+1;assert(tv101ReadUpdate(p,n,&pos,&r)==-1);
    free(p);puts("PASS: 122 updates / 120 AUs; resets, unknown flags, every truncation, bounds, NAL prefixes");return 0;
}
