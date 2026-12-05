#include "coop_native_player_property_snapshot.h"
#include <string.h>

#define LIMIT UINT64_C(0x8000000000)
enum { MAX_NODES=13, NODE_BYTES=0x48 };
typedef struct PropertyRead {
    XcxNativePlayerPropertySnapshot value;
    unsigned char identity[0x10];
    uint64_t header[5],addresses[MAX_NODES];
    unsigned char nodes[MAX_NODES][NODE_BYTES];
    unsigned used,base_mask,first_seen;
} PropertyRead;
static uint64_t qword(const void *p){uint64_t v;memcpy(&v,p,8);return v;}
static uint32_t word(const void *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint16_t half(const void *p){uint16_t v;memcpy(&v,p,2);return v;}
static int span(uint64_t p,size_t n){return p>=0x10000 && p<LIMIT && n<=LIMIT-p;}
static int pointer(uint64_t p,size_t n){return !(p&7) && span(p,n);}
static int get(XcxNativePlayerPropertyRead r,uint64_t p,void *out,size_t n){return span(p,n) && r(p,out,n);}
static int overlap(uint64_t a,size_t an,uint64_t b,size_t bn){return a<b+bn && b<a+an;}

static int node(XcxNativePlayerPropertyRead read,uint64_t address,uint64_t parent,
    uint64_t lower,uint64_t upper,PropertyRead *raw){
    if(!address)return 1;
    if(!pointer(address,NODE_BYTES) || raw->used>=raw->header[4] ||
       overlap(address,NODE_BYTES,raw->value.record,0x38))return 0;
    for(unsigned j=0;j<raw->used;j++)
        if(overlap(address,NODE_BYTES,raw->addresses[j],NODE_BYTES))return 0;
    unsigned i=raw->used++;raw->addresses[i]=address;
    unsigned char *bytes=raw->nodes[i];
    if(!get(read,address,bytes,NODE_BYTES) || qword(bytes+0x10)!=parent)return 0;
    uint32_t key=word(bytes+0x20);uint16_t length=half(bytes+0x46);
    if(key<lower || key>=upper)return 0;
    if(!node(read,qword(bytes),address,lower,key,raw))return 0;
    if(!raw->first_seen++)if(raw->header[1]!=address)return 0;
    if(key<10){
        static const uint16_t sizes[10]={16,4,12,8,24,1,844,80,8,1};
        if(length!=sizes[key])return 0;
        raw->base_mask|=1u<<key;
    }else{
        unsigned index=key==10?0:key==266?1:key==522?2:3;
        if(index==3 || (length && length!=80))return 0;
        XcxNativePlayerStatusProperty *s=&raw->value.status[index];
        s->node=address;s->length=length;
        if(length){
            uint64_t data=qword(bytes+0x28);
            if(!pointer(data,80) || !get(read,data,s->row,80))return 0;
            raw->value.live_mask|=1u<<index;
        }else raw->value.empty_mask|=1u<<index;
    }
    return node(read,qword(bytes+8),address,(uint64_t)key+1,upper,raw);
}
static int snapshot(uint64_t record,uint64_t id,XcxNativePlayerPropertyRead read,PropertyRead *out){
    memset(out,0,sizeof *out);out->value.record=record;out->value.native_id=id;
    for(unsigned i=0;i<3;i++)out->value.status[i].length=-1;
    if(!pointer(record,0x38) || !get(read,record,out->identity,sizeof out->identity) ||
       qword(out->identity)!=id || half(out->identity+8)!=3 || (out->identity[0xc]&2) ||
       !get(read,record+0x10,out->header,sizeof out->header) ||
       out->header[4]<10 || out->header[4]>MAX_NODES || !out->header[2] ||
       !node(read,out->header[2],record+0x20,0,UINT64_C(0x100000000),out) ||
       out->used!=out->header[4] || out->base_mask!=0x3ff)return 0;
    out->value.node_count=out->used;return 1;
}
int xcx_native_player_property_snapshot(uint64_t record,uint64_t id,
    XcxNativePlayerPropertyRead read,XcxNativePlayerPropertySnapshot *out){
    if(out)memset(out,0,sizeof *out);
    if(!out || !read || !id)return 0;
    PropertyRead first,second;
    if(!snapshot(record,id,read,&first) || !snapshot(record,id,read,&second) ||
       memcmp(&first,&second,sizeof first))return 0;
    *out=first.value;return 1;
}
