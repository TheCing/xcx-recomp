#include "coop_native_player_pending.h"
#include "coop_native_enemy_packet.h"
#include <string.h>

#define MAIN_BASE UINT64_C(0x7000000000)
static int pointer(uint64_t p) { return p>=0x10000 && p<UINT64_C(0x8000000000)-0x2000 && !(p&7); }
static int get(XcxNativePlayerPendingRead r,uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<UINT64_C(0x8000000000) && n<=UINT64_C(0x8000000000)-p && r(p,out,n);
}
static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0]|(uint16_t)p[1]<<8); }
static uint64_t u64(const unsigned char *p) {
    uint64_t n=0;for(unsigned i=0;i<8;i++)n|=(uint64_t)p[i]<<(8*i);return n;
}
static int history_valid(const XcxNativePlayerPendingHistory *h,uint64_t child,
    uint64_t control,uint64_t id,unsigned direction) {
    if(!h || h->count>XCX_NATIVE_PLAYER_HISTORY || h->next>=XCX_NATIVE_PLAYER_HISTORY)return 0;
    if(!h->count)return !h->child && !h->control && !h->native_id && !h->direction && !h->next;
    return h->child==child && h->control==control && h->native_id==id && h->direction==direction;
}
/* Bounded native queue scan. 64 entries in strict mode; relaxed admission
   raises it (V143: after a host world reset the TX queue passed 64 while
   outbound was held for the rebind, and every later check refused, so the
   guest never acknowledged and the queue could never drain). Every read
   stays bounded and double-sampled. */
static unsigned queue_limit=64;
void xcx_native_player_pending_set_queue_limit(unsigned limit){queue_limit=limit>=64 && limit<=1024?limit:64;}
/* Relaxed admission (V107): the original publisher's multi-fragment TX
   nodes. Each fragment has its own node; node+0x20 holds count, index,
   length, offset and total (V106 manual: 2, 0, 74, 0, 1402), and the shared
   payload vector holds the whole publication. Strict mode keeps single
   fragments only. */
static int relaxed_fragments;
void xcx_native_player_pending_set_fragments(int enabled){relaxed_fragments=!!enabled;}
static unsigned single_max(unsigned type){
    return type==3?(relaxed_fragments?XCX_NATIVE_PLAYER_CHUNK_MAX:XCX_NATIVE_PLAYER_PAYLOAD_MAX):
        (relaxed_fragments?(unsigned)XCX_NATIVE_ENEMY_PAYLOAD_MAX:247u);   /* V252: whole enemy record with status rows */
}
static int fragment_shape(const unsigned char *f,unsigned type){
    unsigned count=f[0],index=f[1],length=u16(f+2),offset=u16(f+4),total=u16(f+6);
    if(count==1)return !index && !offset && length && length<=single_max(type) && length==total;
    return relaxed_fragments && type==3 && count>=2 && count<=XCX_NATIVE_PLAYER_FRAGMENTS_MAX && index<count &&
        length && length<=XCX_NATIVE_PLAYER_CHUNK_MAX && length<total && total<=XCX_NATIVE_PLAYER_TOTAL_MAX &&
        offset<=total-length;
}
static const char *reason="none";static uint64_t reason_id;static unsigned reason_sequence;
static unsigned char reason_node[0x48];static unsigned reason_node_size;
/* Every enemy identity a world reset retired in this session (V98 manual: the
   first reset's removal node stays queued forever - it is never acknowledged -
   so after the second reset a single "latest retired" ID let it fail the scans
   again). Up to XCX_NATIVE_RETIRED_IDS; the oldest is replaced beyond that. */
enum { RETIRED_LIMIT=XCX_NATIVE_RETIRED_IDS };
static uint64_t retired_ids[RETIRED_LIMIT];static unsigned retired_count,retired_next,retired_skips;
void xcx_native_player_pending_set_retired(uint64_t native_id){
    if(!native_id){retired_count=retired_next=0;memset(retired_ids,0,sizeof retired_ids);return;}
    for(unsigned i=0;i<retired_count;i++)if(retired_ids[i]==native_id)return;
    retired_ids[retired_next]=native_id;retired_next=(retired_next+1)%RETIRED_LIMIT;
    if(retired_count<RETIRED_LIMIT)retired_count++;
}
unsigned xcx_native_player_pending_retired_ids(uint64_t *out,unsigned capacity){
    unsigned n=retired_count<capacity?retired_count:capacity;
    if(out)for(unsigned i=0;i<n;i++)out[i]=retired_ids[i];
    return n;
}
unsigned xcx_native_player_pending_retired_skips(void){return retired_skips;}
/* Milestone 2: shared natural enemies that died. The original publisher's
   removal node (kind1) and their last publications stay queued until the peer
   acknowledges them; the scans pass over those nodes, and acknowledgements of
   them need no published history (the removal is not a published record). */
static uint64_t dead_ids[RETIRED_LIMIT];static unsigned dead_count,dead_next;
void xcx_native_player_pending_set_dead(uint64_t native_id){
    if(!native_id)return;
    for(unsigned i=0;i<dead_count;i++)if(dead_ids[i]==native_id)return;
    dead_ids[dead_next]=native_id;dead_next=(dead_next+1)%RETIRED_LIMIT;
    if(dead_count<RETIRED_LIMIT)dead_count++;
}
static int dead(uint64_t id){
    for(unsigned i=0;i<dead_count;i++)if(id && dead_ids[i]==id)return 1;
    return 0;
}
static int skip_retired(uint64_t node_id){
    if(!node_id)return 0;
    if(dead(node_id)){if(retired_skips!=~0u)retired_skips++;return 1;}
    for(unsigned i=0;i<retired_count;i++)if(retired_ids[i]==node_id) {
        if(retired_skips!=~0u)retired_skips++;
        return 1;
    }
    return 0;
}
const unsigned char *xcx_native_player_pending_reason_node(unsigned *size){if(size)*size=reason_node_size;return reason_node;}
static int enemy_control_node(const unsigned char *node);
static int refuse(const char *why,uint64_t id,unsigned sequence){reason=why;reason_id=id;reason_sequence=sequence;reason_node_size=0;return 0;}
static int refuse_node(const char *why,const unsigned char *node,unsigned size,uint64_t id,unsigned sequence){
    refuse(why,id,sequence);if(size>sizeof reason_node)size=sizeof reason_node;
    memcpy(reason_node,node,size);reason_node_size=size;return 0;
}
const char *xcx_native_player_pending_reason(uint64_t *native_id,unsigned *sequence){
    if(native_id)*native_id=reason_id;if(sequence)*sequence=reason_sequence;return reason;
}
int xcx_native_player_pending_record(XcxNativePlayerPendingHistory *h,
    uint64_t child,uint64_t control,uint64_t id,unsigned direction,const XcxNativePlayerPacket *p) {
    if(!h || !p || !pointer(child) || !pointer(control) || child!=control+0x20 || !id ||
       (direction!=XCX_NATIVE_PLAYER_ACK_RECEIVED && direction!=XCX_NATIVE_PLAYER_ACK_SENT) ||
       p->record_count>XCX_NATIVE_PLAYER_RECORDS || p->fragment_count>XCX_NATIVE_PLAYER_RECORDS ||
       !history_valid(h,child,control,id,direction))return 0;
    XcxNativePlayerPendingHistory next=*h;
    /* Records, then relaxed fragments: one history entry per publication. */
    for(unsigned i=0;i<(unsigned)p->record_count+p->fragment_count;i++) {
        int fragment=i>=p->record_count;
        const XcxNativePlayerPropertyFragment *f=fragment?&p->fragments[i-p->record_count]:NULL;
        uint64_t native_id=fragment?f->native_id:p->records[i].native_id;
        unsigned kind=fragment?f->kind:p->records[i].kind;
        uint16_t sequence=fragment?f->sequence:p->records[i].sequence;
        if(native_id!=id || (kind!=2 && kind!=3) || (fragment && !relaxed_fragments))return 0;
        int found=0;for(unsigned j=0;j<next.count;j++)if(next.sequences[j]==sequence)found=1;
        if(found)continue;
        next.child=child;next.control=control;next.native_id=id;next.direction=direction;
        next.sequences[next.next]=sequence;next.next=(next.next+1)%XCX_NATIVE_PLAYER_HISTORY;
        if(next.count<XCX_NATIVE_PLAYER_HISTORY)next.count++;
    }
    *h=next;return 1;
}

int xcx_native_player_pending_acks(uint64_t child,uint64_t control,uint64_t id,
    unsigned direction,const XcxNativePlayerPacket *p,const XcxNativePlayerPendingHistory *history,
    XcxNativePlayerPropertyAck out[XCX_NATIVE_PLAYER_ACKS],XcxNativePlayerPendingRead read) {
    if(out)memset(out,0,sizeof(*out)*XCX_NATIVE_PLAYER_ACKS);
    if(!p || !out || p->ack_count>XCX_NATIVE_PLAYER_ACKS)return 0;
    if(!p->ack_count)return 1;
    XcxNativePlayerPendingObject object={id,3,history};
    return xcx_native_player_pending_acks_many(child,control,direction,p,&object,1,out,read);
}

int xcx_native_player_pending_acks_many(uint64_t child,uint64_t control,
    unsigned direction,const XcxNativePlayerPacket *p,
    const XcxNativePlayerPendingObject *objects,size_t object_count,
    XcxNativePlayerPropertyAck out[XCX_NATIVE_PLAYER_ACKS],XcxNativePlayerPendingRead read) {
    if(out)memset(out,0,sizeof(*out)*XCX_NATIVE_PLAYER_ACKS);
    if(!p || !out || p->ack_count>XCX_NATIVE_PLAYER_ACKS || (object_count && !objects) ||
       object_count>XCX_NATIVE_PLAYER_PENDING_OBJECTS || (!object_count && p->ack_count) || !read || !pointer(child) || !pointer(control) ||
       child!=control+0x20 ||
       (direction!=XCX_NATIVE_PLAYER_ACK_RECEIVED && direction!=XCX_NATIVE_PLAYER_ACK_SENT))return refuse("ack arguments",0,0);
    for(size_t i=0;i<object_count;i++) {
        const XcxNativePlayerPendingObject *o=&objects[i];
        if(!o->native_id || (o->native_type!=3 && o->native_type!=4) ||
           (o->history && !history_valid(o->history,child,control,o->native_id,direction)))return refuse("ack object history binding",o->native_id,0);
        for(size_t j=0;j<i;j++)if(o->native_id==objects[j].native_id)return refuse("ack duplicate object",o->native_id,0);
    }
    uint64_t owners[4],owners_again[4],vt,vt_again;
    if(!get(read,control,owners,sizeof owners) || owners[0]!=MAIN_BASE+0x1ca2000 ||
       (int64_t)owners[1]<0 || owners[1]>0x100000 || (int64_t)owners[2]<0 || owners[2]>0x100000 ||
       !get(read,child,&vt,8) || vt!=MAIN_BASE+0x1ca1e38)return refuse("pending check line 70",0,70);
    uint64_t root=child+(direction==XCX_NATIVE_PLAYER_ACK_RECEIVED?0xb0:0x130);
    uint64_t q[8],again[8];
    if(!get(read,root+0x10,q,sizeof q) || q[6]>queue_limit || (!object_count && q[6]))return refuse("pending check line 73 (queue count in id)",q[6],73);
    unsigned per=direction==XCX_NATIVE_PLAYER_ACK_RECEIVED?56:32;
    unsigned stride=direction==XCX_NATIVE_PLAYER_ACK_RECEIVED?0x48:0x80;
    if(q[6]) {
        if(!pointer(q[0]) || !pointer(q[1]) || !pointer(q[2]) || !pointer(q[3]) ||
           q[0]>q[1] || q[1]>=q[2] || q[2]>q[3] || q[3]-q[0]>(uint64_t)queue_limit*8 ||
           q[5]>(uint64_t)queue_limit*per || q[6]>(uint64_t)queue_limit*per-q[5] || q[5]+q[6]>(q[2]-q[1])/8*per)return refuse("pending check line 79",0,79);
    }
    uint64_t found=0;
    for(unsigned i=0;i<p->ack_count;i++)if(dead(p->acks[i].native_id))found|=UINT64_C(1)<<i;
    for(unsigned i=0;i<p->ack_count;i++)for(size_t j=0;j<object_count;j++) {
        const XcxNativePlayerPendingObject *o=&objects[j];
        if(p->acks[i].native_id!=o->native_id || !o->history)continue;
        for(unsigned k=0;k<o->history->count;k++)
            if(p->acks[i].sequence==o->history->sequences[k])found|=UINT64_C(1)<<i;
    }
    /* Encoded TX entries can exist before send. Pending native presence alone
       must never authorize an ACK for an unpublished sequence. RX history is
       likewise recorded only after the complete native delivery returns. */
    if(found!=((UINT64_C(1)<<p->ack_count)-1)) {
        for(unsigned i=0;i<p->ack_count;i++)if(!(found&(UINT64_C(1)<<i)))
            return refuse("ack without published history",p->acks[i].native_id,p->acks[i].sequence);
        return refuse("pending check line 94",0,94);
    }
    for(uint64_t i=0;i<q[6];i++) {
        uint64_t index=q[5]+i,block,block_again,node;
        uint64_t slot=q[1]+(index/per)*8;
        unsigned char prefix[0x28],prefix_again[0x28];
        if(!get(read,slot,&block,8) || !pointer(block))return refuse("pending check line 100",0,100);
        node=block+(index%per)*stride;
        if(!get(read,node,prefix,sizeof prefix) || !get(read,node,prefix_again,sizeof prefix_again) ||
           memcmp(prefix,prefix_again,sizeof prefix) || !get(read,slot,&block_again,8) || block_again!=block)return refuse("pending check line 103",0,103);
        uint64_t node_id;uint16_t sequence,type=0;
        if(direction==XCX_NATIVE_PLAYER_ACK_RECEIVED) {
            node_id=u64(prefix+0x10);sequence=u16(prefix+0x1c);
            type=u16(prefix+0x18);
            /* V209: an opaque native object's node is the original receiver's (player_packet.h). */
            if(skip_retired(node_id) || xcx_native_opaque_id(node_id) || xcx_native_opaque_type(type))continue;
            if(enemy_control_node(prefix))type=4; /* an enemy's completion control */
            else if((type!=3 && type!=4) || !xcx_native_player_publication_cutoff(sequence,u16(prefix+0x1a)) ||
               (prefix[0x1e]!=2 && prefix[0x1e]!=3) || (prefix[0x1f] && type!=4) ||
               !fragment_shape(prefix+0x20,type))return refuse_node("TX queue node shape",prefix,sizeof prefix,node_id,sequence);
        } else {
            node_id=u64(prefix);sequence=u16(prefix+8);
            if(skip_retired(node_id) || xcx_native_opaque_id(node_id))continue;
            /* Original bbc370 stores the publication kind from wire+0xe at
               RX+0x20, then flags at+0x21. RX nodes retain no object type;
               the caller's independently pinned ID/type supplies that bound. */
            /* +0x22 is zero on the complete single-fragment path; relaxed
               (V107) also allows a partial multi-fragment reassembly. */
            /* V173: flags (+0x21) are the original record flags (an enemy
               retired alive sends 2); allowed for enemy objects below. */
            if((prefix[0x20]!=2 && prefix[0x20]!=3) ||
               (prefix[0x22] && (!relaxed_fragments || prefix[0x22]>=(1u<<XCX_NATIVE_PLAYER_FRAGMENTS_MAX))))
                return refuse_node("RX queue node shape",prefix,sizeof prefix,node_id,sequence);
        }
        int allowed=0;
        for(size_t j=0;j<object_count;j++)
            if(node_id==objects[j].native_id &&
               (direction==XCX_NATIVE_PLAYER_ACK_SENT || type==objects[j].native_type) &&
               (direction!=XCX_NATIVE_PLAYER_ACK_SENT || !prefix[0x21] || objects[j].native_type==4))allowed=1;
        if(!allowed)return refuse(direction==XCX_NATIVE_PLAYER_ACK_RECEIVED?"TX queue node of an unpinned object":
            "RX queue node of an unpinned object",node_id,sequence);
    }
    if(!get(read,root+0x10,again,sizeof again) || memcmp(q,again,sizeof q) ||
       !get(read,control,owners_again,sizeof owners_again) || memcmp(owners,owners_again,sizeof owners) ||
       !get(read,child,&vt_again,8) || vt!=vt_again || found!=((UINT64_C(1)<<p->ack_count)-1))return refuse("pending check line 129",0,129);
    memcpy(out,p->acks,p->ack_count*sizeof *out);return 1;
}

/* Relaxed (step 3): a host enemy's kind0 completion control queued for TX
   (type 0, purge == sequence). With several shared enemies the native
   publisher queues these between publications; they are not publications
   and are matched to an enemy object by id only. */
static int enemy_control_node(const unsigned char *node){
    return relaxed_fragments && (u64(node+0x10)>>48)==1 && !u16(node+0x18) && !node[0x1e] && !node[0x1f] &&
        u16(node+0x1a)==u16(node+0x1c);
}
static int publication_shape(const unsigned char *p,size_t size) {
    if(!p || size<25)return refuse("pending check line 134",0,134);
    unsigned type=u16(p+8),length=u16(p+18);
    return u64(p) && (type==3 || type==4) &&
        xcx_native_player_publication_cutoff(u16(p+12),u16(p+10)) &&
        (p[14]==2 || p[14]==3) && (!p[15] || type==4) && p[16]==1 && fragment_shape(p+16,type) && size==24u+length;
}
int xcx_native_player_pending_publications(uint64_t child,uint64_t control,
    const XcxNativePlayerPendingObject *objects,size_t object_count,
    const XcxNativePlayerPendingPublication *publications,size_t publication_count,
    XcxNativePlayerPendingRead read) {
    if(!read || !objects || !object_count || object_count>XCX_NATIVE_PLAYER_PENDING_OBJECTS || !publications ||
       !publication_count || publication_count>XCX_NATIVE_CARRIER_RECORDS || !pointer(child) ||
       !pointer(control) || child!=control+0x20)return refuse("pending check line 148",0,148);
    for(size_t i=0;i<object_count;i++) {
        if(!objects[i].native_id || (objects[i].native_type!=3 && objects[i].native_type!=4))return refuse("pending check line 150",0,150);
        for(size_t j=0;j<i;j++)if(objects[i].native_id==objects[j].native_id)return refuse("pending check line 151",0,151);
    }
    for(size_t i=0;i<publication_count;i++) {
        const unsigned char *p=publications[i].bytes;
        if(!publication_shape(p,publications[i].size))return refuse("pending check line 155",0,155);
        int allowed=u16(p+8)==4 && dead(u64(p));   /* milestone 2: its nodes are passed over */
        for(size_t j=0;j<object_count;j++)
            if(u64(p)==objects[j].native_id && u16(p+8)==objects[j].native_type)allowed=1;
        if(!allowed)return refuse("pending check line 159",0,159);
        for(size_t j=0;j<i;j++) {
            const unsigned char *other=publications[j].bytes;
            if(u64(p)==u64(other) && u16(p+12)==u16(other+12))return refuse("pending check line 162",0,162);
        }
    }
    uint64_t owners[4],owners_again[4],vt,vt_again,q[8],again[8];
    uint64_t root=child+0xb0;
    if(!get(read,control,owners,sizeof owners) || owners[0]!=MAIN_BASE+0x1ca2000 ||
       (int64_t)owners[1]<0 || owners[1]>0x100000 || (int64_t)owners[2]<0 || owners[2]>0x100000 ||
       !get(read,child,&vt,8) || vt!=MAIN_BASE+0x1ca1e38 ||
       !get(read,root+0x10,q,sizeof q) || !q[6] || q[6]>queue_limit ||
       !pointer(q[0]) || !pointer(q[1]) || !pointer(q[2]) || !pointer(q[3]) ||
       q[0]>q[1] || q[1]>=q[2] || q[2]>q[3] || q[3]-q[0]>(uint64_t)queue_limit*8 ||
       q[5]>(uint64_t)queue_limit*56 || q[6]>(uint64_t)queue_limit*56-q[5] || q[5]+q[6]>(q[2]-q[1])/8*56)return refuse("pending check line 173 (queue count in id)",q[6],173);
    uint64_t found=0;
    /* Milestone 2: a dead natural enemy's last publications are not matched
       (its queue nodes are passed over); identity is the recorded dead id. */
    for(size_t j=0;j<publication_count;j++)if(u16(publications[j].bytes+8)==4 && dead(u64(publications[j].bytes)))found|=UINT64_C(1)<<j;
    for(uint64_t i=0;i<q[6];i++) {
        uint64_t index=q[5]+i,slot=q[1]+(index/56)*8,block,block_again;
        unsigned char node[0x48],node_again[0x48],payload[XCX_NATIVE_PLAYER_CHUNK_MAX],payload_again[XCX_NATIVE_PLAYER_CHUNK_MAX];
        uint64_t storage[8],storage_again[8];
        if(!get(read,slot,&block,8) || !pointer(block) ||
           !get(read,block+(index%56)*0x48,node,sizeof node))return refuse("pending check line 180",0,180);
        unsigned length=u16(node+0x22),type=u16(node+0x18);
        if(skip_retired(u64(node+0x10)) || xcx_native_opaque_id(u64(node+0x10)) || xcx_native_opaque_type(type))continue;
        if(enemy_control_node(node)){
            int known=0;
            for(size_t j=0;j<object_count;j++)if(u64(node+0x10)==objects[j].native_id && objects[j].native_type==4)known=1;
            if(!known)return refuse("publication TX queue control of an unpinned object",u64(node+0x10),u16(node+0x1c));
            continue;
        }
        /* Relaxed (V107): a fragment node of a multi-fragment publication.
           Its vector holds the whole publication; it never matches one of the
           single-fragment publications proven here. */
        int fragmented=node[0x20]!=1;
        if(fragmented?!(u64(node+0x10) && type==3 && xcx_native_player_publication_cutoff(u16(node+0x1c),u16(node+0x1a)) &&
                       (node[0x1e]==2 || node[0x1e]==3) && (!node[0x1f] || type==4) && fragment_shape(node+0x20,type)):
           !publication_shape(node+0x10,24u+length))return refuse_node("publication TX queue node shape",node,sizeof node,u64(node+0x10),u16(node+0x1c));
        unsigned stored=fragmented?u16(node+0x26):length;
        int allowed=0;
        for(size_t j=0;j<object_count;j++)
            if(u64(node+0x10)==objects[j].native_id && type==objects[j].native_type)allowed=1;
        if(!allowed)return refuse("publication TX queue node of an unpinned object",u64(node+0x10),u16(node+0x1c));
        /* bb9660 retains a shared vector at node+38/+40. baea80 copies
           node+10's header, node+20's fragment and *vector+fragment offset.
           The vector lives at control+20 with begin/end/capacity/allocator. */
        uint64_t vector=u64(node+0x38),storage_control=u64(node+0x40);
        if(!pointer(storage_control) || vector!=storage_control+0x20 ||
           !get(read,storage_control,storage,sizeof storage) || storage[0]!=MAIN_BASE+0x1ca2038 ||
           (int64_t)storage[1]<0 || storage[1]>0x100000 ||
           (int64_t)storage[2]<0 || storage[2]>0x100000 ||
           storage[3]!=storage[7] || !pointer(storage[3]) ||
           storage[4]<0x10000 || storage[4]>=UINT64_C(0x8000000000) ||
           storage[5]<storage[4] || storage[6]<storage[5] ||
           storage[5]-storage[4]!=stored ||
           storage[6]-storage[4]>(type==3?(relaxed_fragments?XCX_NATIVE_PLAYER_TOTAL_MAX:XCX_NATIVE_PLAYER_PAYLOAD_MAX):
                                   (relaxed_fragments?(unsigned)XCX_NATIVE_ENEMY_PAYLOAD_MAX:247u)) ||
           (!fragmented && (!get(read,storage[4],payload,length) || !get(read,storage[4],payload_again,length) ||
            memcmp(payload,payload_again,length))) ||
           !get(read,storage_control,storage_again,sizeof storage_again) ||
           memcmp(storage,storage_again,sizeof storage) ||
           !get(read,block+(index%56)*0x48,node_again,sizeof node_again) ||
           memcmp(node,node_again,sizeof node) || !get(read,slot,&block_again,8) || block!=block_again)return refuse("pending check line 204",0,204);
        for(size_t j=0;j<publication_count;j++) {
            const unsigned char *p=publications[j].bytes;
            if(u64(p)!=u64(node+0x10) || u16(p+12)!=u16(node+0x1c))continue;
            if(fragmented || (found&(UINT64_C(1)<<j)) || publications[j].size!=24u+length ||
               memcmp(p,node+0x10,24) || memcmp(p+24,payload,length))return refuse("pending check line 209",0,209);
            found|=UINT64_C(1)<<j;
        }
    }
    return found==((UINT64_C(1)<<publication_count)-1) &&
        get(read,root+0x10,again,sizeof again) && !memcmp(q,again,sizeof q) &&
        get(read,control,owners_again,sizeof owners_again) && !memcmp(owners,owners_again,sizeof owners) &&
        get(read,child,&vt_again,8) && vt==vt_again;
}
int xcx_native_player_pool_top(uint32_t free_count,uint32_t used_count,unsigned needed,int relaxed,unsigned *top){
    if(top)*top=0;
    /* V223: 63 commands at most (was 24), the caller's bound (capacity() in the flow). */
    if(!top || !needed || needed>63 || free_count>256 || used_count>256)return 0;
    if(relaxed?free_count+used_count!=256 || free_count<needed:free_count!=256 || used_count)return 0;
    *top=free_count;return 1;
}
