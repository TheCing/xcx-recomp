#include "coop_native_action_end_effect.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static int array(uint64_t p,uint32_t count,unsigned stride){
    return pointer(p) && count && count<=256 && (uint64_t)count*stride<=RT_ADDRESS_LIMIT-p;
}
static int row(uint64_t p,uint64_t base,uint32_t count,unsigned stride){
    return p>=base && p-base<(uint64_t)count*stride && (p-base)%stride==0;
}

static int once(uint64_t actor,uint32_t handle,uint64_t component,
    XcxNativeActionEndEffectSample *s,const char **why){
    uint64_t route,relocation;uint32_t self;uint8_t type;
    memset(s,0,sizeof *s);s->actor=actor;s->handle=handle;s->component=component;
    if(!pointer(actor) || !pointer(component) || !rd(actor+0xb4,&type,1) || type!=2 ||
       !rd(actor+0x130,&self,4) || self!=handle || !rd(actor+0x230,&route,8) || route!=component ||
       !rd(component,&s->vtable,8) || s->vtable!=MAIN(0x1c327d0) ||
       !rd(component+8,&s->component_handle,4) || s->component_handle!=handle ||
       !rd(component+0x10,&s->owner,8) || s->owner!=actor)
        return held(why,"effect230 current actor/component owner");
    if(!rd(component+0xb8,&s->sentinel,8) || s->sentinel!=component+0xc0 ||
       !rd(s->sentinel,&s->next,8) || !rd(s->sentinel+8,&s->previous,8) ||
       !pointer(s->node=s->next) || s->node==s->sentinel || s->previous!=s->node ||
       !rd(component+0x11c,&s->node_count,4) || s->node_count!=1)
        return held(why,"effect230 single active cleanup node");
    /* Original1df150 allocates 0x50-byte cleanup rows from component+110.
       Original1dca40 owns the primary 0x68-byte rows at component+98; the
       cleanup descriptor is a primary row's payload at +10. No wire pointer
       supplies either allocation or descriptor. */
    if(!rd(component+0x110,&s->node_base,8) || !rd(component+0x118,&s->node_capacity,4) ||
       !array(s->node_base,s->node_capacity,0x50) ||
       !row(s->node,s->node_base,s->node_capacity,0x50) ||
       !rd(s->node,&s->node_next,8) || s->node_next!=s->sentinel ||
       !rd(s->node+8,&s->node_previous,8) || s->node_previous!=s->sentinel ||
       !rd(s->node+0x10,&s->effect_handle,8) || !s->effect_handle || s->effect_handle==UINT64_MAX ||
       !rd(s->node+0x18,&s->descriptor,8) || !pointer(s->descriptor))
        return held(why,"effect230 owned cleanup row/handle");
    if(!rd(component+0x98,&s->primary_base,8) || !rd(component+0xa0,&s->primary_capacity,4) ||
       !rd(component+0xa4,&s->primary_count,4) || !array(s->primary_base,s->primary_capacity,0x68) ||
       !s->primary_count || s->primary_count>s->primary_capacity || s->descriptor<s->primary_base+0x10 ||
       !row(s->descriptor-0x10,s->primary_base,s->primary_capacity,0x68) ||
       !rd(s->descriptor+0x52,&s->cleanup_flag,1) || s->cleanup_flag!=1)
        return held(why,"effect230 owned descriptor/cleanup flag");

    /* Original35e810 removes the unique matching row: last-row removal
       (coop_original_player_end_engine_check) and middle rows by an
       order-preserving SDK memmove of the later rows
       (coop_original_player_end_secondary_middle_check, every index 0..3).
       Multiple component nodes remain outside the proven route. V129's host
       refused a guest defeat with the match not last. */
    if(!rd(MAIN(0x1dbf4c8),&s->secondary,8) || !pointer(s->secondary) ||
       !rd(s->secondary,&s->secondary_vtable,8) || s->secondary_vtable!=MAIN(0x1c4a618) ||
       !rd(s->secondary+0x2810,&s->secondary_count,8) || !s->secondary_count || s->secondary_count>256)
        return held(why,"effect230 secondary manager initialization/count");
    unsigned matches=0;
    for(unsigned i=0;i<s->secondary_count;i++){
        if(!rd(s->secondary+0x10+(uint64_t)i*0x28,&s->secondary_handles[i],8))
            return held(why,"effect230 secondary handle read");
        if(s->secondary_handles[i]==s->effect_handle){
            s->secondary_match=i;matches++;
        }
    }
    if(matches!=1)return held(why,"effect230 unique secondary handle");

    if(!rd(MAIN(0x1d55310),&s->engine_holder,8) || s->engine_holder!=MAIN(0x1df6100) ||
       !rd(s->engine_holder,&s->engine,8) || !pointer(s->engine) ||
       !rd(MAIN(0x1d55348),&relocation,8) || relocation!=MAIN(0x1c24bd0) ||
       !rd(s->engine+0x20,&s->engine_vtable,8) || s->engine_vtable!=MAIN(0x1c24be0) ||
       !rd(s->engine+0x22a1c,&s->lock,4) || s->lock)
        return held(why,"effect230 engine initialization/uncontended lock");
    if(!rd(s->engine+0x1088,&s->buckets,8) || !pointer(s->buckets) ||
       !rd(s->engine+0x1090,&s->bucket_count,8) || !s->bucket_count || s->bucket_count>65536 ||
       s->bucket_count*8>RT_ADDRESS_LIMIT-s->buckets)
        return held(why,"effect230 engine bucket bounds");
    s->bucket_index=(s->bucket_count&(s->bucket_count-1))?
        s->effect_handle%s->bucket_count:s->effect_handle&(s->bucket_count-1);
    /* The captured original268a0 path matches the first node. Keep that narrow
       path; do not traverse arbitrary engine chains or normalize the handle. */
    if(!rd(s->buckets+8*s->bucket_index,&s->predecessor,8) || !pointer(s->predecessor) ||
       !rd(s->predecessor,&s->hash_node,8) || !pointer(s->hash_node) ||
       !rd(s->hash_node,&s->hash_next,8) || !rd(s->hash_node+8,&s->hash_value,8) ||
       s->hash_value!=s->effect_handle || !rd(s->hash_node+0x10,&s->hash_key,8) ||
       s->hash_key!=s->effect_handle || !rd(s->hash_node+0x18,&s->effect_id,4) || !s->effect_id)
        return held(why,"effect230 exact first engine handle/ID");

    if(!rd(MAIN(0x1d662a0),&s->ring_holder,8) || s->ring_holder!=MAIN(0x2768860) ||
       !rd(s->ring_holder,&s->ring,8) || !pointer(s->ring) ||
       !rd(s->ring,&s->consumer,8) || !rd(s->ring+8,&s->producer,8) ||
       !rd(s->ring+0x10,&s->begin,8) || !rd(s->ring+0x18,&s->end,8) ||
       !rd(s->ring+0x20,&s->ring_capacity,4) || s->ring_capacity!=0x40000 ||
       !pointer(s->begin) || s->end<=s->begin || s->end>=RT_ADDRESS_LIMIT ||
       s->end-s->begin!=s->ring_capacity || ((s->consumer|s->producer)&3) ||
       s->consumer<s->begin || s->consumer>s->producer || s->producer>=s->end ||
       !rd(s->ring+0x9c,&s->producer_count,4) || s->producer_count)
        return held(why,"effect230 initialized linear command ring");
    /* Originala67e10 requires strictly more than size20+4 bytes for this linear
       branch. This observes room for one command, not an allocation guarantee.
       Native locking, atomic producer bookkeeping and queue behavior remain. */
    if(s->end-s->producer<=24 || !plat_mem_readable(s->producer,20))
        return held(why,"effect230 current linear command room");
    return 1;
}

int xcx_native_action_end_effect_sample(uint64_t actor,uint32_t handle,uint64_t component,
    XcxNativeActionEndEffectSample *out,const char **why){
    XcxNativeActionEndEffectSample first,second;
    if(why)*why=NULL;
    if(!out)return held(why,"effect230 missing output");
    memset(out,0,sizeof *out);
    if(!once(actor,handle,component,&first,why) || !once(actor,handle,component,&second,why))return 0;
    if(memcmp(&first,&second,sizeof first))return held(why,"effect230 cleanup/engine snapshot changed");
    *out=first;return 1;
}
