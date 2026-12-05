#include "coop_native_enemy_action_script.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define TABLE MAIN(0x1dfca38)
#define POOL MAIN(0x1e02a58)
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int name(uint64_t p,unsigned char bytes[8]){return p>=0x10000 && rd(p,bytes,8);}
static int attack_name(const unsigned char bytes[8]){return !memcmp(bytes,"com_atk",8);}

/* Native35c740 uses Murmur3(seed0) on the name. This constant is a semantic
   lookup key, not a replacement script or a network-supplied resource. */
#define ATTACK_HASH UINT32_C(0xced07818)

static int once(XcxNativeEnemyActionScriptSample *s,const char **why){
    unsigned char row[24],text[8],pool[0x208],modules[48*16],classes[48*8];
    uint64_t request;unsigned matches=0,free_index=32;
    memset(s,0,sizeof *s);
    if(!rd(MAIN(0x1e02a50),&s->action_ready,1) || !(s->action_ready&1) ||
       !rd(TABLE,&s->action_vtable,8) || s->action_vtable!=MAIN(0x1c252e0) ||
       !rd(TABLE+0x6010,&s->action_count,8) || !s->action_count || s->action_count>512)
        return held(why,"enemy action script table initialization");
    for(unsigned i=0;i<s->action_count;i++){
        uint64_t at=TABLE+0x3010+24*i;
        if(!rd(at,row,sizeof row))return held(why,"enemy action script row read");
        if(u32(row)==42){
            if(++matches!=1 || !name(u64(row+16),text) || !attack_name(text))
                return held(why,"enemy action42 script identity");
            s->action_index=i;s->action_row=at;s->script_name=u64(row+16);
        }
    }
    if(matches!=1)return held(why,"enemy action42 script missing");
    /* Original3df5c0/3cde50 register these exact native module/class tables.
       13e5310 and13e5ca0 each have48 bounded slots; no pointer is followed. */
    if(!rd(MAIN(0x47a7968),modules,sizeof modules) || !rd(MAIN(0x47a7c68),classes,sizeof classes))
        return held(why,"enemy action script registration read");
    matches=0;
    for(unsigned i=0;i<48;i++)if(u64(modules+16*i)==MAIN(0x1793b75)){
        if(++matches!=1 || u64(modules+16*i+8)!=MAIN(0x1d84b00))return held(why,"enemy action script native module");
        s->module_index=i;
    }
    if(matches!=1)return held(why,"enemy action script native module missing");
    matches=0;
    for(unsigned i=0;i<48;i++)if(u64(classes+8*i)==MAIN(0x1d82cf0)){matches++;s->class_index=i;}
    if(matches!=1)return held(why,"enemy action script native class");
    if(!rd(MAIN(0x1e02c60),&s->pool_ready,1) || !(s->pool_ready&1) || !rd(POOL,pool,sizeof pool) ||
       (s->pool_vtable=u64(pool))!=MAIN(0x1c25300))return held(why,"enemy action script reference pool");
    matches=0;
    for(unsigned i=0;i<32;i++){
        const unsigned char *r=pool+8+16*i;uint32_t refs=u32(r),state=u32(r+4);
        if(state>3 || refs>INT32_MAX || (!state && refs) || (state==3 && refs) || ((state==1 || state==2) && !refs))
            return held(why,"enemy action script reference state");
        if(!name(u64(r+8),text))return held(why,"enemy action script resource name read");
        if(!state){
            if(text[0])return held(why,"enemy action script free resource name");
            if(free_index==32)free_index=i;continue;
        }
        if(attack_name(text)){
            if(++matches!=1 || state==3 || !refs || refs==INT32_MAX)return held(why,"enemy action script resource retiring/duplicate");
            s->pool_index=i;s->pool_state=state;s->references=refs;
        }
    }
    if(!matches){
        if(free_index==32)return held(why,"enemy action script resource capacity");
        s->pool_index=free_index;
    }
    if(!rd(MAIN(0x1e02c68),&s->loader,8) || !pointer(s->loader) ||
       !rd(s->loader,&s->loader_vtable,8) || s->loader_vtable!=MAIN(0x1c4a520) ||
       !rd(s->loader+8,&s->loader_secondary,8) || s->loader_secondary!=MAIN(0x1c4a540))
        return held(why,"enemy action script loader ownership");
    s->slot=s->loader+0x3a8+0xb8*s->pool_index;
    if(!rd(s->slot,s->slot_bytes,sizeof s->slot_bytes) || u64(s->slot_bytes)!=MAIN(0x1c4a438) ||
       !pointer(s->buffer=u64(s->slot_bytes+0x10)) || (s->slot_capacity=u32(s->slot_bytes+0x18))!=0x8000 ||
       s->slot_bytes[0xb1]!=1 || !plat_mem_readable(s->buffer,s->slot_capacity))
        return held(why,"enemy action script initialized slot");
    s->slot_flags=u32(s->slot_bytes+8);s->slot_status=u32(s->slot_bytes+0xac);request=u64(s->slot_bytes+0xa0);
    /* A native first-free/queued row must still have an unused slot. A loaded
       row is either genuine asynchronous load(5), loaded(6), linked(0xe), or
       running(0x2e). The native error bit0x10 is never accepted. */
    if(s->pool_state<2){
        /* Native35b340 leaves the previous filename/buffer bytes in a freed
           slot. Only flags/request/status define this unused branch. */
        if(s->slot_flags || request || s->slot_status)
            return held(why,"enemy action script free slot occupied");
    }else{
        if((s->slot_flags!=5 && s->slot_flags!=6 && s->slot_flags!=0xe && s->slot_flags!=0x2e) ||
           s->slot_status>1 || u32(s->slot_bytes+0x9c)!=7 || !attack_name(s->slot_bytes+0x1c) ||
           ((s->slot_flags&1)?(!pointer(request) || s->slot_status):request!=0))
            return held(why,"enemy action script existing slot state");
    }
    /* Original35c740 may copy a cached native asset before falling back to
       genuine async IO. Bound that copy to the constructor-owned0x8000 buffer.
       Empty cache is valid and must not require a synthetic preload. */
    if(!rd(s->loader+0x1b40,&s->cache_begin,8) || !rd(s->loader+0x1b48,&s->cache_end,8) ||
       !rd(s->loader+0x1b50,&s->cache_capacity,8))return held(why,"enemy action script cache read");
    if(!s->cache_begin){
        if(s->cache_end || s->cache_capacity)return held(why,"enemy action script cache bounds");
    }else{
        if(!pointer(s->cache_begin) || s->cache_end<s->cache_begin || s->cache_capacity<s->cache_end ||
           (s->cache_end-s->cache_begin)%24 || (s->cache_capacity-s->cache_begin)%24 ||
           (s->cache_capacity-s->cache_begin)/24>1024)
            return held(why,"enemy action script cache bounds");
        matches=0;
        for(uint64_t p=s->cache_begin;p<s->cache_end;p+=24){
            if(!rd(p,row,sizeof row))return held(why,"enemy action script cache row read");
            if(u32(row+16)==ATTACK_HASH){
                if(++matches!=1 || !pointer(s->cached_asset=u64(row)) ||
                   (s->cached_size=u64(row+8))!=1680 || !plat_mem_readable(s->cached_asset,s->cached_size) ||
                   !rd(s->cached_asset,s->asset_header,sizeof s->asset_header))
                    return held(why,"enemy action script cached asset");
                s->cached=1;s->cached_hash=ATTACK_HASH;
            }
        }
    }
    return 1;
}

int xcx_native_enemy_action_script_sample(XcxNativeEnemyActionScriptSample *out,const char **why){
    XcxNativeEnemyActionScriptSample a,b;
    if(why)*why=0;if(!out)return held(why,"enemy action script output");memset(out,0,sizeof *out);
    if(!once(&a,why) || !once(&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy action script snapshot changed");
    *out=a;return 1;
}
