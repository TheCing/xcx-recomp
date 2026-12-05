#include "coop_native_enemy_status22.h"
#include "cfg.h"
#include "coop_native_enemy_floor.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "coop_native_enemy_spec.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*24;
    if(h&0x80000000u)slot+=0x1a028;
    return rd(slot+0x20,&generation,4) && generation==(h&0x7ffffu) &&
        rd(slot+0x10,&actor,8) && pointer(actor)?actor:0;
}
typedef struct {
    uint64_t battle,effect,asset,definition_count,definition_header[2],getters[3],descriptors[11];
    uint32_t hashes[11],getter_code[3][2];
    unsigned char battle_header[24],effect_header[24],basename[10],asset_header[28],definition[48],bank[0x2190];
    uint8_t ready;
} StatusSample;
static int relaxed(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static int bank_valid(const unsigned char *bank,const XcxNativePlayerCombatBinding *p,
    const XcxNativeEnemyCombatBinding *e,const char **why){
    if(u32(bank+8)!=e->handle)return held(why,"enemy status22 bank owner");
    if(relaxed()) {
        /* Relaxed (milestone 1): every populated slot by structure - state,
           definition range, finite timers and angle (any status a player or
           the enemy applies; the Tyrant's status22 was the only proven one). */
        for(unsigned i=1;i<63;i++){
            const unsigned char *row=bank+0x10+0x88*i;uint32_t state=u32(row+0x78);
            if(!state)continue;
            uint32_t definition=u32(row+4);
            if(state>4 || !definition || definition>=512 || (u32(row+0x14)&0x7f800000u)==0x7f800000u ||
               (u32(row+0x18)&0x7f800000u)==0x7f800000u || (u32(row+0x1c)&0x7fffffffu)>0x43340000u)
                return held(why,"enemy status bank structure");
        }
        return 1;
    }
    for(unsigned i=0;i<63;i++){
        const unsigned char *row=bank+0x10+0x88*i;uint32_t state=u32(row+0x78);
        if(!state)continue;
        if(i!=14 || (state!=1 && state!=2 && state!=4) ||
           (u32(row)!=p->local_handle && u32(row)!=p->remote_handle) ||
           u32(row+4)!=22 || u32(row+8) || row[0xc]!=1)
            return held(why,"enemy status22 bank slot/source/state");
        if(u32(row+0x14)>0x41a00000u || u32(row+0x18)!=0x41a00000u ||
           (u32(row+0x1c)&0x7fffffffu)>0x43340000u || u32(row+0x2c)!=25 ||
           u32(row+0x30)!=0x41700000u || u32(row+0x38) || u32(row+0x3c) ||
           u32(row+0x44) || u32(row+0x48) || u32(row+0x50) || u32(row+0x54) ||
           u64(row+0x60) || u64(row+0x68) || u64(row+0x70) || u32(row+0x7c)!=(p->role==2))
            return held(why,"enemy status22 bank parameters/resources/role");
        /* Native application and received markers are independent wrapping
           bytes. Neither is an actor identity or a monotonic counter. */
    }
    return 1;
}
static int once(const XcxNativePlayerCombatBinding *p,const XcxNativeEnemyCombatBinding *e,
    StatusSample *s,const char **why){
    memset(s,0,sizeof *s);
    if((p->role!=1 && p->role!=2) || (p->local_id>>48)!=p->role ||
       (p->remote_id>>48)!=3-p->role || !p->controller || !p->session ||
       p->controller!=e->controller || p->session!=e->session || e->ready!=1 ||
       (e->id>>48)!=1 || e->hp<xcx_native_enemy_hp_floor() || e->max_hp!=xcx_native_enemy_spec_max_hp() || e->hp>e->max_hp ||
       !pointer(e->actor) || !pointer(e->battle) ||
       p->local_handle==p->remote_handle || p->local_actor==p->remote_actor ||
       e->actor==p->local_actor || e->actor==p->remote_actor ||
       resolve(e->handle)!=e->actor || resolve(p->local_handle)!=p->local_actor ||
       resolve(p->remote_handle)!=p->remote_actor)
        return held(why,"enemy status22 owned generations/session");
    if(!rd(e->actor+0x200,&s->battle,8) || s->battle!=e->battle ||
       !rd(s->battle,s->battle_header,24) || u64(s->battle_header)!=MAIN(0x1c31748) ||
       u32(s->battle_header+8)!=e->handle ||
       (u64(s->battle_header+16) && u64(s->battle_header+16)!=e->actor) ||
       !rd(s->battle+0x358,s->bank,sizeof s->bank))
        return held(why,"enemy status22 battle/bank");
    if(!bank_valid(s->bank,p,e,why))return 0;
    /* Relaxed: the Tyrant-only status22 definition and asset route below is
       not required; the battle, bank and owners above remain checked. */
    if(relaxed())return 1;
    if(!rd(MAIN(0x1e0b0e8),&s->ready,1) || !(s->ready&1) ||
       !rd(MAIN(0x1e02cc8),s->definition_header,16) ||
       s->definition_header[0]!=MAIN(0x1c25360) || s->definition_header[1]!=MAIN(0x1c25398) ||
       !rd(MAIN(0x1e08cd8),&s->definition_count,8) || s->definition_count<22 || s->definition_count>512 ||
       !rd(MAIN(0x1e030c8),s->definition,48))return held(why,"enemy status22 definition ready");
    const unsigned char *d=s->definition;
    if(u32(d)!=22 || d[4]!=14 || d[5]!=255 || d[6]!=1 || d[7] || u32(d+8) ||
       u32(d+0x24)!=25 || u64(d+0x28))return held(why,"enemy status22 definition identity");
    for(unsigned i=0;i<6;i++)if(u32(d+12+4*i)!=(i==5?0x41f00000u:0x41a00000u))
        return held(why,"enemy status22 definition duration");
    if(!rd(e->actor+0x220,&s->effect,8) || !pointer(s->effect) ||
       !rd(s->effect,s->effect_header,24) || u64(s->effect_header)!=MAIN(0x1c306b8) ||
       u32(s->effect_header+8)!=e->handle || u64(s->effect_header+16)!=e->actor ||
       !rd(MAIN(0x1c306b8)+0x10,s->getters,24))return held(why,"enemy status22 effect owner/type");
    static const unsigned classes[3]={9,0x34,0x37};
    for(unsigned i=0;i<3;i++){
        if(s->getters[i]<MOD_MAIN_BASE || s->getters[i]>=MAIN(0x1700000) ||
           !rd(s->getters[i],s->getter_code[i],8) ||
           s->getter_code[i][0]!=(0x52800000u|(classes[i]<<5)) || s->getter_code[i][1]!=0xd65f03c0u)
            return held(why,"enemy status22 effect class");
    }
    if(!rd(s->effect+0x2e0,s->basename,10) || memcmp(s->basename,"en_090402",10) ||
       !rd(s->effect+0x328,&s->asset,8) || !pointer(s->asset) ||
       !rd(s->asset+0xa8,s->asset_header,28) || !u64(s->asset_header) ||
       u32(s->asset_header+24)!=11 || !pointer(u64(s->asset_header+16)) ||
       !rd(u64(s->asset_header+16),s->descriptors,sizeof s->descriptors))
        return held(why,"enemy status22 asset name/table");
    for(unsigned i=0;i<11;i++){
        /* Original3511f0 tests the hash before reading a descriptor name or
           resource. Reject even a collision: only its null-result route has
           been proven. Do not follow resource pointers or fabricate a result. */
        if(!pointer(s->descriptors[i]) || !rd(s->descriptors[i]+0xb0,&s->hashes[i],4) ||
           s->hashes[i]==77769670u)return held(why,"enemy status22 nonnull/unreadable resource route");
    }
    return 1;
}
int xcx_native_enemy_status22_inspect(const XcxNativePlayerCombatBinding *p,
    const XcxNativeEnemyCombatBinding *e,XcxNativeEnemyStatus22Applied *out,const char **why){
    if(why)*why="enemy status22 arguments";
    if(out)memset(out,0,sizeof *out);
    if(!p || !e)return 0;
    StatusSample a,b;
    if(!once(p,e,&a,why) || !once(p,e,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy status22 resources changed");
    if(out){
        const unsigned char *row=a.bank+0x10+14*0x88;
        out->source=u32(row);out->state=u32(row+0x78);out->remote=u32(row+0x7c);
        out->revision=row[0x80];out->received=row[0x81];
    }
    if(why)*why="enemy status22 owned null-resource route";
    return 1;
}
int xcx_native_enemy_status22_check(const XcxNativePlayerCombatBinding *p,
    const XcxNativeEnemyCombatBinding *e,const char **why){
    return xcx_native_enemy_status22_inspect(p,e,NULL,why);
}
int xcx_native_enemy_status22_object(uint64_t object,const XcxNativeEnemyBaseline *b,const char **why){
    uint8_t marker,marker_again;uint64_t count,count_again;unsigned char row[80],again[80];
    if(!b || b->valid!=1 || b->effect_seen>1 || b->effect_present>b->effect_seen || !pointer(object) ||
       !rd(object+0x388,&marker,1) || marker!=b->current[180] ||
       !rd(object+0x1740,&count,8) || (relaxed()?(count<b->effect_present || count>8):count!=b->effect_present))
        return held(why,"enemy status22 object marker/count");
    if(count && b->effect_present){
        if(!rd(object+0x390,row,80) || !rd(object+0x390,again,80) || memcmp(row,again,80) ||
           row[0]!=b->effect_row[0] || memcmp(row+8,b->effect_row+8,17) ||
           memcmp(row+28,b->effect_row+28,4) || memcmp(row+36,b->effect_row+36,37))
            return held(why,"enemy status22 object row");
    }
    if(!rd(object+0x388,&marker_again,1) || marker_again!=marker ||
       !rd(object+0x1740,&count_again,8) || count_again!=count)
        return held(why,"enemy status22 object changed");
    return 1;
}
