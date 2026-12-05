#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_combat_drain.h"
#include "coop_native_combat_runtime.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_skell.h"
#include "coop_native_admission.h"
#include "coop_native_session_roster.h"
#include "coop_local_backend.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { POOL_BYTES=0xf8, PEER_STRIDE=0x20830, PEER_CAPACITY=5 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned trace_count,refusal_count;
static struct { uint32_t size;unsigned char bytes[512]; } refused[8];
typedef struct DrainSnapshot {
    unsigned char pool[POOL_BYTES],nodes[PEER_CAPACITY][0x30],object[0x30],frame[72],packed[512];
    uint64_t path[PEER_CAPACITY],value,head,count,object_address,buffer;
    uint64_t slots[256],raw_rings[4],session_vector[3],session_peer[2],interface_pair[2];
    uint32_t used,packed_size;unsigned walked;
} DrainSnapshot;
static int ptr(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x100000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int scalar(uint64_t p,uint64_t *v){return rd(p,v,8);}
static int pool_identity(uint64_t controller,uint64_t pool,unsigned char *bytes){
    uint64_t global,vt;uint8_t mission;
    return ptr(controller) && ptr(pool) && scalar(MAIN(0x1dfc980),&global) && global==pool &&
        scalar(controller,&vt) && vt==MAIN(0x1c56bc0) && rd(controller+0x10e9,&mission,1) && !mission &&
        rd(pool,bytes,POOL_BYTES) && u64(bytes)==MAIN(0x1c565f0) && u64(bytes+0x10)==controller &&
        bytes[0x98]<=1 && u64(bytes+0xc8)==MAIN(0x1c56650) &&
        u32(bytes+0xe8)==1 && u32(bytes+0xf0)==PEER_CAPACITY &&
        ptr(u64(bytes+0xe0)) && u64(bytes+0xd0)==u64(bytes+0xe0) &&
        u64(bytes+0xd8)==u64(bytes+0xe0)+(uint64_t)PEER_CAPACITY*PEER_STRIDE;
}
static int snapshot(uint64_t controller,uint64_t pool,uint64_t session,
    uint64_t peer,uint64_t peer_control,DrainSnapshot *s){
    memset(s,0,sizeof *s);uint64_t iface,vt;
    if(!pool_identity(controller,pool,s->pool) || !scalar(controller+0x10f8,&iface) || !ptr(iface) ||
       !rd(iface,s->interface_pair,16) || s->interface_pair[0]!=MAIN(0x1c57430) || s->interface_pair[1]!=controller ||
       !scalar(MAIN(0x1c57430)+0x18,&vt) || vt!=MAIN(0x462f14) ||
       !rd(session+0xe8,s->session_vector,24) || !ptr(s->session_vector[0]) ||
       s->session_vector[1]!=s->session_vector[0]+16 || s->session_vector[2]<s->session_vector[1] ||
       s->session_vector[2]-s->session_vector[0]>256 ||
       !rd(s->session_vector[0],s->session_peer,16) || s->session_peer[0]!=peer || s->session_peer[1]!=peer_control ||
       !rd(u64(s->pool+0xd8),&s->used,4) || (s->used&~31u))return 0;
    unsigned used=0;for(unsigned i=0;i<PEER_CAPACITY;i++)used+=(s->used>>i)&1;
    if(!used || used!=u32(s->pool+0xec) || used!=u64(s->pool+0x30))return 0;
    /* Validate precisely the original lower-bound search, including every
       parent/link it will follow. Allocation bits bind the selected peer value
       to the original fixed block pool, not just a readable tree pointer. */
    uint64_t node=u64(s->pool+0x20),parent=pool+0x20,candidate=0,lower=0,upper=UINT64_MAX;
    unsigned selected=0;
    while(node){
        if(s->walked>=used || !ptr(node))return 0;
        for(unsigned i=0;i<s->walked;i++)if(s->path[i]==node)return 0;
        unsigned i=s->walked++;s->path[i]=node;
        if(!rd(node,s->nodes[i],sizeof s->nodes[i]) || u64(s->nodes[i]+0x10)!=parent)return 0;
        uint64_t key=u64(s->nodes[i]+0x20);
        if(key<lower || key>upper)return 0;
        parent=node;
        if(key>=1){candidate=node;selected=i;upper=key?key-1:0;node=u64(s->nodes[i]);}
        else {lower=key+1;node=u64(s->nodes[i]+8);}
    }
    if(!candidate || u64(s->nodes[selected]+0x20)!=1)return 0;
    s->value=u64(s->nodes[selected]+0x28);uint64_t base=u64(s->pool+0xe0);
    if(s->value<base || s->value-base>=(uint64_t)PEER_CAPACITY*PEER_STRIDE ||
       (s->value-base)%PEER_STRIDE || !(s->used&(1u<<((s->value-base)/PEER_STRIDE))) ||
       !rd(s->value,s->slots,sizeof s->slots) || !scalar(s->value+0x800,&s->count) ||
       !scalar(s->value+0x808,&s->head) || !s->count || s->count>8 || s->head>=256 ||
       !rd(s->value+0x10810,s->raw_rings,16) || !rd(s->value+0x20820,s->raw_rings+2,16) ||
       s->raw_rings[0]>8192 || s->raw_rings[1]>=8192 || s->raw_rings[2]>8192 || s->raw_rings[3]>=8192)return 0;
    for(unsigned i=0;i<256;i++){
        unsigned distance=(i+256-(unsigned)s->head)&255;
        if(distance<s->count ? !ptr(s->slots[i]) : s->slots[i]!=0)return 0;
        if(distance<s->count)for(unsigned j=0;j<i;j++)if(s->slots[j]==s->slots[i])return 0;
    }
    s->object_address=s->slots[s->head];
    if(!rd(s->object_address,s->object,sizeof s->object) || u64(s->object)!=MAIN(0x1c56610) ||
       u32(s->object+8)!=1 || u64(s->object+0x10) || u64(s->object+0x18)!=1 ||
       u32(s->object+0x20)!=1)return 0;
    s->buffer=u64(s->object+0x28);s->packed_size=u32(s->object+0x24);
    if(!ptr(s->buffer))return 0;
    /* Larger or unfamiliar heads remain unsupported. At most512 bytes from
       the same proven owned head may be observed for bounded diagnostics. */
    if(s->packed_size<=sizeof s->packed && s->packed_size && !rd(s->buffer,s->packed,s->packed_size))return 0;
    if(s->packed_size==64)memcpy(s->frame+8,s->packed,64);
    return 1;
}
static void trace_refused(const DrainSnapshot *s,const char *why){
    if(refusal_count==8)return;
    unsigned n=s->packed_size<=sizeof s->packed?s->packed_size:0;
    for(unsigned i=0;i<refusal_count;i++)if(refused[i].size==s->packed_size && !memcmp(refused[i].bytes,s->packed,n))return;
    refused[refusal_count].size=s->packed_size;memcpy(refused[refusal_count++].bytes,s->packed,n);
    static const char digits[]="0123456789abcdef";char hex[1025];
    for(unsigned i=0;i<n;i++){hex[2*i]=digits[s->packed[i]>>4];hex[2*i+1]=digits[s->packed[i]&15];}hex[2*n]=0;
    rt_log("native combat drain refused: ms %llu capture %u peer 1 packed %u captured %u reason %s hex %s; exact owned queue head, untouched by bridge",
        (unsigned long long)plat_now_ms(),refusal_count,s->packed_size,n,why,hex);
}
/* Selection does not grant authority to any ignored record. Preserve all48
   bytes of exactly one original category2/subtype6 record; only the enclosing
   length changes. The original mode-off consumer still discards companions. */
static const char *select_damage(DrainSnapshot *s){
    if(s->packed_size==64)return NULL;
    if(s->count!=1)return "batch requires one queued head";
    if(s->packed_size<16 || s->packed_size>512 || u32(s->packed)!=s->packed_size ||
       u32(s->packed+4) || u64(s->packed+8)!=4)return "unsupported packed batch header";
    unsigned offset=16,records=0,damage=0,selected=0;
    while(offset<s->packed_size){
        if(++records>8 || s->packed_size-offset<8)return "unsupported batch framing";
        uint32_t header=u32(s->packed+offset);unsigned bytes=((header>>8)&255u)*8u;
        if(bytes>s->packed_size-offset-8)return "unsupported batch framing";
        if((header&0xff0000u)==0x20000u && (header&255u)==6){
            if(header!=0x20506 || ++damage>1)return "batch requires exactly one supported damage";
            selected=offset;
        }
        offset+=8+bytes;
    }
    if(offset!=s->packed_size || damage!=1)return "batch requires exactly one supported damage";
    memcpy(s->frame+8,s->packed,16);uint32_t length=64;memcpy(s->frame+8,&length,4);
    memcpy(s->frame+24,s->packed+selected,48);return NULL;
}
/* V235 (passthrough): every damage record of the batch, one after the other.
   The batch may hold several (0x20506, 48 bytes each) next to other records;
   `pick` selects the one copied into the frame, *total receives their number. */
static const char *select_damage_at(DrainSnapshot *s,unsigned pick,unsigned *total){
    if(s->count!=1)return "batch requires one queued head";
    if(s->packed_size<16 || s->packed_size>512 || u32(s->packed)!=s->packed_size ||
       u32(s->packed+4) || u64(s->packed+8)!=4)return "unsupported packed batch header";
    unsigned offset=16,records=0,damage=0,selected=0;
    while(offset<s->packed_size){
        if(++records>16 || s->packed_size-offset<8)return "unsupported batch framing";
        uint32_t header=u32(s->packed+offset);unsigned bytes=((header>>8)&255u)*8u;
        if(bytes>s->packed_size-offset-8)return "unsupported batch framing";
        if((header&0xff0000u)==0x20000u && (header&255u)==6){
            if(header!=0x20506)return "unsupported damage record";
            if(damage==pick)selected=offset;
            damage++;
        }
        offset+=8+bytes;
    }
    if(offset!=s->packed_size || !damage)return "batch holds no supported damage";
    if(total)*total=damage;
    if(pick>=damage)return "damage record index";
    memcpy(s->frame+8,s->packed,16);uint32_t length=64;memcpy(s->frame+8,&length,4);
    memcpy(s->frame+24,s->packed+selected,48);return NULL;
}
/* The source of a guest damage record: the local player, or the Skell the
   local player drives (V234 manual: the original names the Skell as the
   source of a Skell weapon's hit, and the drain refused every such batch). */
static int own_source(uint64_t source,const XcxNativePlayerCombatBinding *p){
    uint64_t skell=xcx_native_skell_local_id();
    return source && (source==p->local_id || (skell && source==skell));
}
static int drain_one(Cpu *c,uint64_t controller){
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*role=cfg_get("XCX_NATIVE_SESSION"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"living") || !role || strcmp(role,"guest") || !custom || strcmp(custom,"off") ||
       !c || c!=kern_cpu() || atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    int result=0,locked=0;Cpu saved=*c;uint64_t pool;unsigned char initial[POOL_BYTES];void *scratch=NULL;
    XcxNativePlayerCombatBinding p,after_p;XcxNativeEnemyCombatBinding e,after_e;XcxLocalBackendStatus backend={0};
    DrainSnapshot before,after;XcxNativeCombatFrame frame;const char *why=NULL;
    if(!xcx_native_player_flow_combat_binding(c,&p) || p.role!=2 || p.controller!=controller ||
       !xcx_native_enemy_receive_combat_binding(c,&e) || !e.ready || e.controller!=controller || e.session!=p.session ||
       !xcx_local_backend_status(&backend) || backend.faulted || backend.retired ||
       !scalar(MAIN(0x1dfc980),&pool) || !pool_identity(controller,pool,initial))goto done;
    /* Original457900 locks here and calls456e50, which takes no pool lock.
       Keep that same bracket around validation AND the one-head consumer. */
    if(initial[0x98]){rt_call(c,MAIN(0x17322b0),1,pool+0x78);locked=1;*c=saved;rt_fpcr_sync(c);}
    if(!snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&before) ||
       before.pool[0x98]!=initial[0x98])goto done;
    /* V235: in passthrough a batch may hold several damage records and a
       record may name any shared enemy; each is handed to the original
       sender, whose receiver resolves the target itself. The source must
       still be ours (identity). Other modes: one record, this slot's enemy. */
    unsigned total=1;int pass=xcx_native_passthrough() && before.packed_size!=64;
    why=pass?select_damage_at(&before,0,&total):select_damage(&before);
    if(!why && !xcx_native_combat_frame_decode(before.frame,sizeof before.frame,&frame))why="unsupported combat frame";
    else if(!why && !own_source(frame.source_id,&p))why="source outside the local player and its Skell";
    else if(!why && !xcx_native_passthrough() && frame.target_id!=e.id)why="source or target outside owned pair";
    else if(!why && frame.control!=0x01020081 && frame.control!=0x01020085 && frame.control!=0x01010081 &&
            frame.control!=0x01020101 && frame.control!=0x01020103){
        static unsigned notes;
        if(!xcx_native_passthrough_note(&notes,"combat drain","unsupported native controls"))why="unsupported native controls";
    }
    if(!why && !xcx_native_session_roster_enqueue_admit(controller,p.session,backend.peer.object,backend.peer.control,2,1,
                before.frame,sizeof before.frame,rd))why="reliable enqueue or authority refused";
    if(!xcx_native_player_flow_combat_binding(c,&after_p) || memcmp(&p,&after_p,sizeof p) ||
       !xcx_native_enemy_receive_combat_binding(c,&after_e) || memcmp(&e,&after_e,sizeof e) ||
       !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after))goto done;
    if(pass)(void)select_damage_at(&after,0,NULL);else (void)select_damage(&after);
    if(memcmp(&before,&after,sizeof before))goto done;
    if(why){trace_refused(&before,why);goto done;}
    uint64_t native,counts[2],slot;
    if(before.packed_size==64)native=rt_call(c,MAIN(0x456e50),2,pool,UINT64_C(1));
    else {
        scratch=mem_kernel_alloc(64,16);if(!scratch)goto done;
        memcpy(scratch,before.frame+8,64);
        native=rt_call(c,MAIN(0x45d694),5,controller,UINT64_C(1),UINT64_C(1),(uint64_t)(uintptr_t)scratch,UINT64_C(64));
        /* The sender copies into the native reliable queue before returning.
           Revalidate the unchanged source before original cleanup. An
           uncertain post-send state closes the session, never sends again. */
        if(native || !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after)){result=-1;goto done;}
        if(pass)(void)select_damage_at(&after,0,NULL);else (void)select_damage(&after);
        if(memcmp(&before,&after,sizeof before)){result=-1;goto done;}
        /* V235: the batch's further damage records, each as its own frame. */
        for(unsigned k=1;pass && k<total;k++){
            XcxNativeCombatFrame next;
            if(select_damage_at(&before,k,NULL) || !xcx_native_combat_frame_decode(before.frame,sizeof before.frame,&next) ||
               !own_source(next.source_id,&p) ||
               !xcx_native_session_roster_enqueue_admit(controller,p.session,backend.peer.object,backend.peer.control,2,1,
                    before.frame,sizeof before.frame,rd))continue;
            memcpy(scratch,before.frame+8,64);
            uint64_t sent=rt_call(c,MAIN(0x45d694),5,controller,UINT64_C(1),UINT64_C(1),(uint64_t)(uintptr_t)scratch,UINT64_C(64));
            if(sent || !snapshot(controller,pool,p.session,backend.peer.object,backend.peer.control,&after)){result=-1;goto done;}
            (void)select_damage_at(&after,k,NULL);
            if(memcmp(&before,&after,sizeof before)){result=-1;goto done;}
            xcx_native_enemy_receive_engage(next.target_id);
            static unsigned extra;
            if(extra<32){extra++;rt_log("native combat drain: further damage record %u of %u in the same batch: source-id %llx target-id %llx amount %d control %08x; original sender",
                k+1,total,(unsigned long long)next.source_id,(unsigned long long)next.target_id,next.amount,next.control);}
        }
        rt_call(c,MAIN(0x457240),2,pool,UINT64_C(1));
    }
    if(!rd(before.value+0x800,counts,sizeof counts))result=-1;
    else if(counts[0]==before.count-1 && counts[1]==((before.head+1)&255) &&
            scalar(before.value+8*before.head,&slot) && !slot)result=1;
    else if(before.packed_size==64 && !native && counts[0]==before.count && counts[1]==before.head &&
            scalar(before.value+8*before.head,&slot) && slot==before.object_address)result=0;
    else result=-1;
    if(result==1)xcx_native_enemy_receive_engage(frame.target_id);
    if(trace_count<64){trace_count++;rt_log("native combat drain: ms %llu trace %u peer 1 source-id %llx target-id %llx amount %d control %08x packed %u selected 64 native-result %llu consumed %d; original queue handoff only, companions discarded, no damage receipt",
        (unsigned long long)plat_now_ms(),trace_count,(unsigned long long)frame.source_id,(unsigned long long)frame.target_id,
        frame.amount,frame.control,before.packed_size,(unsigned long long)native,result);}
done:
    if(scratch)mem_kernel_free(scratch,64);
    if(locked)rt_call(c,MAIN(0x17322c0),1,pool+0x78);
    *c=saved;rt_fpcr_sync(c);atomic_flag_clear_explicit(&busy,memory_order_release);return result;
}
/* Milestone 1 step 2: the job's enemy is matched under each shared enemy
   slot in turn; a refusal leaves the native job queued and unchanged. */
int rt_native_combat_drain(Cpu *c,uint64_t controller){
    int result=0;
    for(unsigned slot=0;slot<xcx_native_enemy_slots() && !result;slot++){
        if(!xcx_native_enemy_slot_active(slot))continue;
        unsigned previous=xcx_native_enemy_slot_select(slot);
        result=drain_one(c,controller);
        xcx_native_enemy_slot_select(previous);
    }
    return result;
}
