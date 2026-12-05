#include "coop_native_enemy_damage_callbacks.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int ptr(uint64_t p){return p>=0x10000&&p<RT_ADDRESS_LIMIT-0x10000&&!(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000&&p<RT_ADDRESS_LIMIT&&n<=RT_ADDRESS_LIMIT-p&&plat_mem_read(p,v,n);}
static int held(const char **w,const char *s){if(w)*w=s;return 0;}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int got(uint64_t at,uint64_t expected){uint64_t v;return rd(MOD_MAIN_BASE+at,&v,8)&&v==MOD_MAIN_BASE+expected;}
static int span(uint64_t p,uint64_t n){return ptr(p)&&n<=RT_ADDRESS_LIMIT-p&&plat_mem_readable(p,(size_t)n);}
static int string(const unsigned char *p,unsigned n){return memchr(p,0,n)!=NULL;}
static int same_handle(uint32_t a,uint32_t b){return !((a^b)&0x80000000u)&&((int32_t)a<0?a==b:!((a^b)&0x7ffffu));}
static int array_row(uint64_t p,uint64_t base,uint32_t capacity,unsigned stride){
    return p>=base&&p-base<(uint64_t)capacity*stride&&(p-base)%stride==0;
}

static int effect_list(XcxNativeEnemyDamageCallbacksSample *s,const char **why){
    uint64_t c=s->ui_context;
    if(!c)return 1;
    if(!rd(c+0xb8,&s->effect_sentinel,8)||s->effect_sentinel!=c+0xc0||
       !rd(c+0xc0,&s->effect_next,8)||!rd(c+0xc8,&s->effect_previous,8)||
       !rd(c+0x110,&s->effect_nodes_base,8)||!rd(c+0x118,&s->effect_capacity,4)||
       !rd(c+0x11c,&s->effect_count,4)||s->effect_capacity>256||s->effect_count>s->effect_capacity||s->effect_count>32)
        return held(why,"enemy damage notification effect list bounds");
    if(!s->effect_count)return (s->effect_next==s->effect_sentinel&&s->effect_previous==s->effect_sentinel)||
        held(why,"enemy damage notification empty effect list");
    if(!span(s->effect_nodes_base,(uint64_t)s->effect_capacity*0x50)||
       !rd(c+0x98,&s->effect_primary_base,8)||!rd(c+0xa0,&s->effect_primary_capacity,4)||
       !rd(c+0xa4,&s->effect_primary_count,4)||!s->effect_primary_capacity||s->effect_primary_capacity>256||
       !s->effect_primary_count||s->effect_primary_count>s->effect_primary_capacity||
       !span(s->effect_primary_base,(uint64_t)s->effect_primary_capacity*0x68))
        return held(why,"enemy damage notification effect allocations");
    uint64_t node=s->effect_next,previous=s->effect_sentinel;
    for(unsigned i=0;i<s->effect_count;i++){
        uint64_t *r=s->effect_nodes[i];r[0]=node;
        if(!array_row(node,s->effect_nodes_base,s->effect_capacity,0x50)||!rd(node,r+1,32)||r[2]!=previous||
           r[4]<s->effect_primary_base+0x10||!array_row(r[4]-0x10,s->effect_primary_base,s->effect_primary_capacity,0x68)||
           !rd(r[4]+0x54,&s->effect_flags[i],1))return held(why,"enemy damage notification owned effect node");
        for(unsigned j=0;j<i;j++)if(s->effect_nodes[j][0]==node)return held(why,"enemy damage notification effect cycle");
        previous=node;node=r[1];
    }
    return (node==s->effect_sentinel&&previous==s->effect_previous)||held(why,"enemy damage notification effect tail");
}

static int marker(XcxNativeEnemyDamageCallbacksSample *s,const char **why){
    uint64_t vt[2],bank;unsigned char free_bytes[0x30];uint32_t seen=0;
    /* Original e6cf0 installs this optional manager, two interfaces, flag and
       its 0x21e8-byte allocation. e7490 only enumerates active32 rows and
       writes byte36 of every native handle match. No virtual row calls. */
    if(!got(0x1d55ef8,0x1fefba8)||!rd(MAIN(0x1fefba8),&s->marker,8))
        return held(why,"enemy damage marker global");
    if(!s->marker)return 1;
    if(!ptr(s->marker)||!rd(s->marker,vt,sizeof vt)||vt[0]!=MAIN(0x1c28d40)||vt[1]!=MAIN(0x1c28d68)||
       !rd(s->marker+0x10,&s->marker_flags,4)||!(s->marker_flags&1)||
       !rd(s->marker+0x18,&s->marker_bank,8)||!span(s->marker_bank,0x21e8)||
       !rd(s->marker_bank+0xf00,free_bytes,sizeof free_bytes))return held(why,"enemy damage marker constructor ownership");
    s->marker_free=u32(free_bytes);s->marker_head=u32(free_bytes+4);s->marker_mask=u32(free_bytes+0x2c);
    memcpy(s->marker_indices,free_bytes+8,32);
    if(s->marker_free>32||s->marker_head>31)return held(why,"enemy damage marker free bounds");
    for(unsigned i=0;i<s->marker_free;i++){
        unsigned index=s->marker_indices[(s->marker_head+i)&31];
        if(index>=32||(seen&(1u<<index))||(s->marker_mask&(1u<<index)))return held(why,"enemy damage marker partition");
        seen|=1u<<index;
    }
    if((seen|s->marker_mask)!=UINT32_MAX)return held(why,"enemy damage marker missing partition");
    for(unsigned i=0;i<32;i++)if(s->marker_mask&(1u<<i)){
        uint64_t row=s->marker_bank+0x78*i;
        if(!rd(row+0xc,&s->marker_handles[i],4))return held(why,"enemy damage marker handle read");
        if(same_handle(s->marker_handles[i],s->target_handle)){
            if(s->marker_handles[i]!=s->target_handle||!rd(row+0x36,&s->marker_bytes[i],1)||s->marker_bytes[i]>1)
                return held(why,"enemy damage marker generation/byte");
            s->marker_matches++;
        }
    }
    if(!rd(s->marker+0x18,&bank,8)||bank!=s->marker_bank)return held(why,"enemy damage marker route changed");
    return 1;
}

static int services(const XcxNativeEnemyDamageOwnerSample *o,XcxNativeEnemyDamageCallbacksSample *s,const char **why){
    uint8_t ready;uint64_t vt[3],backlink,global;
    if(!got(0x1d54eb0,0x1dc1620)||!got(0x1d54eb8,0x1dc1498)||
       !rd(MAIN(0x1dc1620),&ready,1)||!(ready&1)||!rd(MAIN(0x1dc1498),vt,sizeof vt)||
       vt[0]!=MAIN(0x1c29128)||vt[1]!=MAIN(0x1c29160)||vt[2]!=MAIN(0x1c29190)||
       !rd(MAIN(0x1dc1618),&s->game_state,4)||!rd(MAIN(0x1dfb600),&ready,1)||!(ready&1)||
       !rd(MAIN(0x1dfb5c8)+0x26,s->mode_counters,sizeof s->mode_counters))return held(why,"enemy damage initialized game services");
    if(!got(0x1d55738,0x1e0b150)||!rd(MAIN(0x1e0b150),&s->proc,8)||!ptr(s->proc)||
       !rd(s->proc,vt,8)||vt[0]!=MAIN(0x1c26460)||
       !rd(s->proc+0x10b0,&s->probability[0],4)||s->probability[0]>100||
       !rd(s->proc+0x10bc,&s->probability[1],4)||s->probability[1]>100)
        return held(why,"enemy damage initialized notification manager");
    /* Existing native95b64 uses its own probability, engagement and state
       decisions. Preserve all states0..4; no forced idle or skipped callback. */
    for(unsigned slot=0;slot<4;slot++){
        uint64_t row=s->proc+8+0x410*slot;
        if(!rd(row,&s->proc_active[slot],4)||s->proc_active[slot]>1||
           !rd(row+8,&s->proc_current[slot],4)||s->proc_current[slot]>16)
            return held(why,"enemy damage notification active/index bounds");
        for(unsigned i=0;i<16;i++)if(!rd(row+0x14+0x28*(i+1)+0x20,&s->proc_states[slot][i],4)||s->proc_states[slot][i]>4)
            return held(why,"enemy damage notification state bounds");
    }
    /* Both original threshold calls use native party slot0. V70's existing
       paired capture and initialized native table agree:4/10/5,5/13/5. */
    for(unsigned j=0;j<2;j++){
        unsigned index=4+j;unsigned char *r=s->proc_rows[j];
        if(!rd(s->proc+8+0x14+0x28*index,r,0x28)||u16(r)!=index||u16(r+2)!=(j?13:10)||
           u16(r+6)!=5||r[0xe]>100||r[0x14]>1)return held(why,"enemy damage threshold notification definitions");
    }
    if(!rd(MAIN(0x1e0cc38),&s->combat,8)||!ptr(s->combat)||!rd(s->combat,vt,8)||vt[0]!=MAIN(0x1c257b8)||
       !rd(s->combat+0x334,&s->combat_gate,1)||s->combat_gate>1)return held(why,"enemy damage combat notification service");
    if(!rd(o->players.controller,vt,8)||vt[0]!=MAIN(0x1c56bc0)||
       !rd(o->players.controller+0x18,&backlink,8)||backlink!=o->players.session||
       !rd(o->players.controller+0x10f8,&s->native_interface,8)||!ptr(s->native_interface)||
       !rd(s->native_interface,vt,16)||vt[0]!=MAIN(0x1c57430)||vt[1]!=o->players.controller||
       !rd(o->players.controller+0x10e8,&s->session_gate,1)||s->session_gate>1||
       !rd(MAIN(0x1dfc980),&s->pool,8)||!ptr(s->pool)||!rd(s->pool,vt,8)||vt[0]!=MAIN(0x1c565f0)||
       !rd(s->pool+0x10,&backlink,8)||backlink!=o->players.controller)
        return held(why,"enemy damage native publication services");
    /* Outer queue authority owns full partitions and aggregate damage budget.
       This only pins the initialized generic job scheduler used by7cfac. */
    if(!rd(MAIN(0x1f8fb30),&s->job_manager,8)||!ptr(s->job_manager)||
       !rd(s->job_manager,vt,8)||vt[0]!=MAIN(0x1c25ee8)||
       !rd(MAIN(0x1dfc980),&global,8)||global!=s->pool)return held(why,"enemy damage initialized job service");
    return 1;
}

static int notification(const XcxNativeEnemyDamageOwnerSample *o,XcxNativeEnemyDamageCallbacksSample *s,const char **why){
    uint64_t route,header[3],count,vt;uint32_t owner_handle;
    if(!rd(s->target+0x238,&s->notification,8)||s->notification!=o->notification)
        return held(why,"enemy damage notification route changed");
    if(!s->notification)return 1; /* Original7372c CBZ. */
    if(!ptr(s->notification)||!rd(s->notification,header,sizeof header)||header[0]!=MAIN(0x1c33bb0)||
       (uint32_t)header[1]!=s->target_handle||header[2]!=s->target||
       !rd(s->notification+0x20,&s->rows,8)||s->rows!=o->notification_rows||
       !rd(s->notification+0x28,&s->row_count,4)||s->row_count!=o->notification_count||
       !rd(s->notification+0x2c,&s->row_capacity,4)||s->row_capacity!=o->notification_capacity||
       !rd(s->notification+0x30,&s->allocator,4)||s->allocator!=o->notification_allocated||
       s->row_count>s->row_capacity||s->row_capacity>XCX_DAMAGE_NOTIFICATION_ROWS||
       (s->row_capacity&&!span(s->rows,(uint64_t)s->row_capacity*0xa8))||
       !rd(s->notification+0xde,&s->notification_enabled,1)||s->notification_enabled>1)
        return held(why,"enemy damage owned notification table");
    for(unsigned i=0;i<s->row_count;i++){
        unsigned char raw[0xc];
        if(!rd(s->rows+0xa8*i,raw,sizeof raw))return held(why,"enemy damage notification selector read");
        s->row_selectors[i][0]=u32(raw);s->row_selectors[i][1]=u32(raw+8);
        if(u32(raw+8)!=0xd1)continue;
        if(u32(raw)!=i||s->d1_count==XCX_DAMAGE_D1_ROWS)return held(why,"enemy damage notification row index/count");
        unsigned char *r=s->d1_rows[s->d1_count++];
        if(!rd(s->rows+0xa8*i,r,0xa8)||u32(r)!=i||u32(r+8)!=0xd1||
           (int32_t)u32(r+0x10)<0||u32(r+0x10)>100||u32(r+0x14)>100||
           (count=u64(r+0x88))>3||!count)return held(why,"enemy damage notification row resource bounds");
        for(unsigned j=0;j<count;j++)if(!string(r+0x18+0x24*j,32)||u32(r+0x38+0x24*j)>31)
            return held(why,"enemy damage notification resource name");
    }
    if(!s->d1_count||!s->notification_enabled)return 1; /* Original natural no-op. */
    if(!rd(s->notification+0x48,s->notification_names,0x64)||!string(s->notification_names,64)||
       !string(s->notification_names+0x44,32)||!rd(s->notification+0xb0,&s->notification_level,4)||
       (s->notification_level&0x7fffffffu)>0x42c80000u)
        return held(why,"enemy damage notification name/finite level");
    /* Native2019b8 uses the initialized generic effect service and a static
       five-slot current-notification table. If a prior slot is live, restrict
       it to this same owned human and a bounded current row. No engine call. */
    if(!got(0x1d57578,0x1ff8990)||!got(0x1d54b20,0x1dbf4c8)||
       !rd(MAIN(0x1ff8990),&s->ui_effect,8)||!rd(MAIN(0x1ff8990)+8,&s->ui_row,4)||
       !rd(MAIN(0x1ff8990)+12,&s->ui_handle,4)||
       ((s->ui_handle&0x8007ffffu)&&s->ui_effect!=UINT64_MAX&&
        (s->ui_handle!=s->target_handle||s->ui_row>=s->row_count)))
        return held(why,"enemy damage current notification slot");
    if(!rd(MAIN(0x1dbf4c8),&s->secondary,8)||!ptr(s->secondary)||!rd(s->secondary,&vt,8)||vt!=MAIN(0x1c4a618)||
       !span(s->secondary,0x2818)||!rd(s->secondary+0x2810,&s->secondary_count,8)||s->secondary_count>256||
       !rd(MAIN(0x1df6100),&s->engine,8)||!ptr(s->engine)||
       !rd(s->engine+0x20,&vt,8)||vt!=MAIN(0x1c24be0)||!span(s->engine,0x22a20))
        return held(why,"enemy damage initialized generic effect services");
    /* This is the actual owned effect component potentially visited after a
       notification is produced. Its native cleanup/engine consumer remains
       inside the declared generic UI boundary, never synthesized here. */
    if(!rd(s->target+0x230,&route,8))return held(why,"enemy damage notification effect route");
    if(route&&(!ptr(route)||!rd(route,header,sizeof header)||header[0]!=MAIN(0x1c327d0)||
       (uint32_t)header[1]!=s->target_handle||header[2]!=s->target||!span(route,0x228)))
        return held(why,"enemy damage notification effect owner");
    s->ui_context=route;
    /* Original1df090 walks the same owning allocations as the already proven
       end cleanup, but reads descriptor54. Only structural ownership is
       checked: zero/nonzero flags retain their original native meaning. */
    if(!effect_list(s,why))return 0;
    if(!rd(s->target+0x130,&owner_handle,4)||owner_handle!=s->target_handle)
        return held(why,"enemy damage notification generation changed");
    return 1;
}

static int once(const XcxNativeEnemyDamageOwnerSample *o,XcxNativeEnemyDamageCallbacksSample *s,const char **why){
    memset(s,0,sizeof *s);s->target=o->target.actor;s->target_handle=o->target.handle;
    return ptr(s->target)&&s->target_handle&&marker(s,why)&&notification(o,s,why)&&services(o,s,why);
}
int xcx_native_enemy_damage_callbacks_sample(const XcxNativeCombatContext *ctx,
    const XcxNativeEnemyDamageOwnerSample *o,XcxNativeEnemyDamageCallbacksSample *out,const char **why){
    if(why)*why="enemy damage callback prerequisites unavailable";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!ctx||!o||ctx->sender_peer!=1||ctx->retained_queue>1)return 0;
    if(ctx->phase==XCX_NATIVE_COMBAT_SEND&&ctx->local_peer==1&&!o->recipient){if(why)*why=NULL;return 1;}
    if(ctx->local_peer!=2||!o->recipient||!o->fresh||ctx->retained_queue||
       (ctx->phase!=XCX_NATIVE_COMBAT_RECEIVE&&ctx->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH))return 0;
    XcxNativeEnemyDamageCallbacksSample a,b;
    if(!once(o,&a,why)||!once(o,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy damage callback snapshot changed");
    *out=a;if(why)*why=NULL;return 1;
}
