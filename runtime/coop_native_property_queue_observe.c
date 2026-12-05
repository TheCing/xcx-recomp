#include "coop_native_property_queue_observe.h"
#include <string.h>

#define LIMIT UINT64_C(0x8000000000)
enum { MAP_SLOTS=64, PER_BLOCK=56, EVENT_BYTES=0x48 };
typedef struct DirtyRead {
    uint64_t header[4],addresses[XCX_NATIVE_PROPERTY_OBSERVE_KEYS];
    unsigned char nodes[XCX_NATIVE_PROPERTY_OBSERVE_KEYS][0x20];
    unsigned used;
} DirtyRead;
typedef struct QueueRead {
    XcxNativePropertyQueueSnapshot value;
    uint64_t header[7],slots[XCX_NATIVE_PROPERTY_OBSERVE_EVENTS];
    uint64_t blocks[XCX_NATIVE_PROPERTY_OBSERVE_EVENTS];
    unsigned char entries[XCX_NATIVE_PROPERTY_OBSERVE_EVENTS][EVENT_BYTES];
    DirtyRead input,trees[XCX_NATIVE_PROPERTY_OBSERVE_EVENTS];
} QueueRead;
static uint64_t qword(const void *p){uint64_t v;memcpy(&v,p,8);return v;}
static uint32_t word(const void *p){uint32_t v;memcpy(&v,p,4);return v;}
static int span(uint64_t p,size_t n){return p>=0x10000 && p<LIMIT && n<=LIMIT-p;}
static int pointer(uint64_t p,size_t n){return !(p&7) && span(p,n);}
static int get(XcxNativePropertyQueueRead r,uint64_t p,void *out,size_t n){return span(p,n) && r(p,out,n);}

static int node(XcxNativePropertyQueueRead read,uint64_t address,uint64_t parent,
    uint64_t lower,uint64_t upper,DirtyRead *raw,XcxNativePropertyDirtySnapshot *out){
    if(!address)return 1;
    if(!pointer(address,0x20) || raw->used>=raw->header[3])return 0;
    for(unsigned i=0;i<raw->used;i++)if(raw->addresses[i]==address)return 0;
    unsigned i=raw->used++;raw->addresses[i]=address;
    unsigned char *bytes=raw->nodes[i];
    if(!get(read,address,bytes,0x20) || qword(bytes+0x10)!=parent)return 0;
    uint32_t key=word(bytes+0x1c);
    if(key<lower || key>=upper)return 0;
    if(!node(read,qword(bytes),address,lower,key,raw,out))return 0;
    if(out->count>=XCX_NATIVE_PROPERTY_OBSERVE_KEYS)return 0;
    if(!out->count && raw->header[0]!=address)return 0;
    out->keys[out->count++]=key;
    return node(read,qword(bytes+8),address,(uint64_t)key+1,upper,raw,out);
}
static int dirty(XcxNativePropertyQueueRead read,uint64_t address,
    DirtyRead *raw,XcxNativePropertyDirtySnapshot *out){
    if(!pointer(address,0x20) || !get(read,address,raw->header,sizeof raw->header) ||
       raw->header[3]>XCX_NATIVE_PROPERTY_OBSERVE_KEYS)return 0;
    out->present=1;out->address=address;
    if(!raw->header[3])return !raw->header[1] && raw->header[0]==address+8;
    if(!raw->header[1] || !node(read,raw->header[1],address+8,0,
       UINT64_C(0x100000000),raw,out))return 0;
    return raw->used==raw->header[3] && out->count==raw->header[3];
}
static int snapshot(uint64_t state,uint64_t id,uint64_t input,
    XcxNativePropertyQueueRead read,QueueRead *out){
    memset(out,0,sizeof *out);out->value.state=state;out->value.owned_id=id;
    if(!pointer(state,0x88) || !get(read,state+0x50,out->header,sizeof out->header))return 0;
    const uint64_t *q=out->header;
    if(q[6]>XCX_NATIVE_PROPERTY_OBSERVE_EVENTS)return 0;
    if(!q[0] && !q[1] && !q[2] && !q[3]){
        if(q[5] || q[6])return 0;
    }else{
        if(!pointer(q[0],8) || !pointer(q[1],0) || !pointer(q[2],0) || !pointer(q[3],0) ||
           q[0]>q[1] || q[1]>q[2] || q[2]>q[3] || q[3]-q[0]>MAP_SLOTS*8 ||
           q[5]>MAP_SLOTS*PER_BLOCK || q[6]>MAP_SLOTS*PER_BLOCK-q[5] ||
           q[5]+q[6]>(q[2]-q[1])/8*PER_BLOCK)return 0;
    }
    out->value.pending_count=(unsigned)q[6];
    for(unsigned i=0;i<q[6];i++){
        uint64_t index=q[5]+i,slot=q[1]+(index/PER_BLOCK)*8,block;
        if(!get(read,slot,&block,8) || !pointer(block,PER_BLOCK*EVENT_BYTES))return 0;
        for(unsigned j=0;j<i;j++)if(out->slots[j]!=slot && out->blocks[j]==block)return 0;
        out->slots[i]=slot;out->blocks[i]=block;
        uint64_t address=block+(index%PER_BLOCK)*EVENT_BYTES;
        unsigned char *bytes=out->entries[i];
        if(!get(read,address,bytes,EVENT_BYTES))return 0;
        if(qword(bytes)!=id)continue;
        unsigned m=out->value.matching_count++;
        XcxNativePropertyEventSnapshot *event=&out->value.events[m];
        event->address=address;event->native_id=id;event->kind=bytes[8];event->flags=bytes[9];
        event->eligibility_byte=bytes[0xc];event->record=qword(bytes+0x10);
        event->record_control=qword(bytes+0x18);event->dirty_present=bytes[0x40];
        if(event->dirty_present>1 || (event->dirty_present &&
           !dirty(read,address+0x20,&out->trees[m],&event->dirty)))return 0;
    }
    return !input || dirty(read,input,&out->input,&out->value.input_dirty);
}
int xcx_native_property_queue_observe(uint64_t state,uint64_t id,uint64_t input,
    XcxNativePropertyQueueRead read,XcxNativePropertyQueueSnapshot *out){
    if(out)memset(out,0,sizeof *out);
    if(!out || !read || !id)return 0;
    QueueRead first,second;
    if(!snapshot(state,id,input,read,&first) || !snapshot(state,id,input,read,&second) ||
       memcmp(&first,&second,sizeof first))return 0;
    *out=first.value;return 1;
}
