#include "coop_native_admission.h"
#include "coop_native_action_runtime.h"
#include "coop_native_enemy_floor.h"
#include "coop_native_action.h"
#include "coop_native_action_weapon.h"
#include "coop_native_action_arts.h"
#include "coop_native_action_equipped.h"
#include "coop_native_action_end_effect.h"
#include "coop_native_action_followup.h"
#include "coop_native_combat_runtime.h"
#include "coop_local_backend.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include "coop_native_enemy_spec.h"
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
enum { CONTROL_BYTES=0x10e4-0x38, MOVEMENT_BYTES=0x216c-0xfa0,
       DESCRIPTOR_BYTES=0x154, RESERVE=64 };
static const char *refusal="native basic actions disabled";
static unsigned refused[2],admitted[2];
static const char *reported[2][8];
static struct { unsigned role,sequence,count,reported; } wedge;
static uint32_t observed_mode,observed_index,observed_target;
static struct {
    const char *term;
    uint64_t actor,manager;
    uint32_t local,slot,valid,enabled,state_id,state_value,id,kind;
    uint16_t resource_class,field74,field76;
    uint8_t field138,field139;
} resource_failure;
const char *xcx_native_action_runtime_refusal(void){return refusal;}
static int held(const char *why){refusal=why;return 0;}
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int readable(uint64_t p,size_t n){return pointer(p) && n<=RT_ADDRESS_LIMIT-p && plat_mem_readable(p,n);}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int enabled(void){
    const char *actions=cfg_get("XCX_NATIVE_ACTIONS"),*combat=cfg_get("XCX_NATIVE_COMBAT"),
        *custom=cfg_get("XCX_COOP_MODE"),*session=cfg_get("XCX_NATIVE_SESSION");
    return actions && !strcmp(actions,"basic") && combat && !strcmp(combat,"living") &&
        custom && !strcmp(custom,"off") && session && (!strcmp(session,"host") || !strcmp(session,"guest"));
}

typedef struct PlayerSample {
    uint64_t actor,kind,manager,movement,action,resource,tags,component,battle;
    uint32_t handle,flags,target,kind_state,weapon_mode,selected,tag_count;
    int32_t hp,max_hp;
    unsigned char kind_header[24],movement_header[40],action_header[33],resource_header[32],battle_header[24];
    unsigned char descriptors[2][DESCRIPTOR_BYTES],enabled[2];
    uint32_t action_id[2],action_enabled[2];
    unsigned char control_queue[CONTROL_BYTES],movement_queue[MOVEMENT_BYTES];
} PlayerSample;
typedef struct EndComponent {
    uint64_t vtable,actor,sentinel,next,previous;
    uint32_t handle,count,valid;
} EndComponent;
typedef struct ArtsCharge {
    uint64_t got[3],owner[6];
    uint32_t header[12];
    unsigned char columns[9],names[33];
    uint8_t ready,loaded,selector,cost;
} ArtsCharge;
typedef struct ArtsResource {
    unsigned char descriptor[DESCRIPTOR_BYTES];
    uint32_t id,readiness;
    uint8_t enabled,active_callback;
    ArtsCharge charge;
} ArtsResource;
typedef struct EndSample {
    uint64_t actor,component220,component230,getter,history,history_vtable;
    uint64_t motion_resource,motion_table;
    uint32_t mode,selected,battle_index,party_handle,history_state;
    uint32_t motion_count;
    int32_t motion_value;
    uint16_t motion_index;
    uint16_t slot;
    uint8_t ready,component_reads;
    EndComponent cleanup[2];
    XcxNativeActionEndEffectSample effect;
} EndSample;
static EndSample end_failure;
static int end_failed;
static const char *end_component_term;
static unsigned end_component_index;
typedef struct DefeatSample {
    EndSample cleanup;
    uint64_t optional;
    uint32_t mode,pending,party_handle;
    uint16_t slot;
    uint8_t initialized,party_ready,party[3],rules[2][24];
} DefeatSample;
typedef struct ActionSample {
    XcxNativePlayerCombatBinding players;
    XcxNativeEnemyCombatBinding enemy;
    uint64_t backend,backend_control,peer,peer_control,child[2],owner;
    uint64_t local_peer,remote_peer;
    PlayerSample local,remote;
    EndSample end;
    DefeatSample defeat;
    XcxNativeActionWeaponSample weapon;
    ArtsResource arts_resources[2];
    XcxNativeActionArtsSample arts;
    XcxNativeActionFollowupSample followup;
} ActionSample;

/* Original queues use a dummy slot0 and a one-based free-index stack.
   One reliable packet may contain eight messages of eight records each.
   Reserve all64 before its admission pass; target3 also enqueues event5d. */
static int queue_valid(const unsigned char *q,unsigned capacity,unsigned stride,
    unsigned link,unsigned free_offset,unsigned free_count_offset,unsigned count_offset){
    unsigned count=u32(q+count_offset),free_count=u32(q+free_count_offset);
    if(count>capacity || free_count>capacity || count+free_count!=capacity || free_count<RESERVE ||
       q[link] || q[free_offset])return 0;
    unsigned char seen[129]={0};unsigned cursor=q[link+1],previous=0,walked=0;
    while(cursor){
        if(cursor>capacity || seen[cursor] || ++walked>count)return 0;
        seen[cursor]=1;const unsigned char *node=q+cursor*stride;
        if(node[link]!=cursor || node[link+2]!=previous)return 0;
        previous=cursor;cursor=node[link+1];
    }
    if(walked!=count || previous!=q[link+2])return 0;
    for(unsigned i=1;i<=free_count;i++){
        unsigned index=q[free_offset+i];if(!index || index>capacity || seen[index])return 0;
        seen[index]=1;
    }
    for(unsigned i=1;i<=capacity;i++)if(!seen[i])return 0;
    return 1;
}
static int descriptor(const unsigned char *d,unsigned index){
    /* Exact two native basic resources observed on both owned players. Pointer
       bytes are never received from the network; matching current local and
       remote descriptors below pins all remaining resource semantics. */
    return u32(d)==(index==8?16u:63u) && u16(d+0x1a)==(index==8?2u:8u) &&
        u32(d+0x1c)==(index==8?3u:1u) && !u16(d+0x74) && !u16(d+0x76) &&
        d[0x138]==(index==9) && d[0x139]==(index==9);
}
static int resource_held(const PlayerSample *s,int local,unsigned i,unsigned valid,const char *term){
    /* Only values already read by the failed guard; valid distinguishes unread
       fields from native zero. Keep the existing grouped reason and log cap. */
    resource_failure.term=term;resource_failure.actor=s->actor;resource_failure.manager=s->manager;
    resource_failure.local=(unsigned)local;resource_failure.slot=8+i;resource_failure.valid=valid;
    resource_failure.enabled=valid&1?s->enabled[i]:0;
    resource_failure.state_id=valid&2?s->action_id[i]:0;
    resource_failure.state_value=valid&4?s->action_enabled[i]:0;
    if(valid&8){
        const unsigned char *d=s->descriptors[i];
        resource_failure.id=u32(d);resource_failure.resource_class=u16(d+0x1a);
        resource_failure.kind=u32(d+0x1c);resource_failure.field74=u16(d+0x74);
        resource_failure.field76=u16(d+0x76);resource_failure.field138=d[0x138];
        resource_failure.field139=d[0x139];
    }
    return held("basic action resource/slot");
}
static int player_sample_mode(uint64_t actor,uint32_t handle,int local,int queues,int living,int structural,PlayerSample *s){
    memset(s,0,sizeof *s);s->actor=actor;s->handle=handle;
    uint8_t type;uint64_t vtable;
    if(!pointer(actor) || !rd(actor+0xb4,&type,1) || type!=2 || !rd(actor+0xd0,&s->flags,4) ||
       !!(s->flags&0x40)!=!local || (s->flags&(1u<<16)) ||
       !rd(actor+0x138,&s->target,4) || !rd(actor+0x1d8,&s->component,8) || !pointer(s->component) ||
       !rd(actor+0x1e0,&s->kind,8) || !pointer(s->kind) ||
       !rd(actor+0x1f8,&s->movement,8) || !pointer(s->movement) ||
       !rd(actor+0x200,&s->battle,8) || !pointer(s->battle))return held("basic actor/component route");
    if(!rd(s->battle,s->battle_header,sizeof s->battle_header) || u64(s->battle_header)!=MAIN(0x1c32150) ||
       u32(s->battle_header+8)!=handle || u64(s->battle_header+16)!=actor ||
       !rd(s->battle+0x250,&s->hp,4) || !rd(s->battle+0x254,&s->max_hp,4) ||
       s->hp<0 || (living && !s->hp) || s->max_hp<=0 || s->hp>s->max_hp)
        return held("basic living player battle");
    if(!rd(s->kind,s->kind_header,sizeof s->kind_header) || u64(s->kind_header)!=MAIN(0x1c300f8) ||
       u32(s->kind_header+8)!=handle || u64(s->kind_header+16)!=actor ||
       !rd(s->kind+0x34,&s->kind_state,4) || (!structural && s->kind_state!=1 && s->kind_state!=2) ||
       !rd(s->kind+0x139c,&s->weapon_mode,4) || (!structural && s->weapon_mode>1) ||
       !rd(s->kind+0x12b8,&s->manager,8) || !pointer(s->manager))return held("basic native kind owner/state");
    if(structural)goto movement_route;
    uint32_t owner;
    if(!rd(s->manager,&vtable,8) || vtable!=MAIN(0x1c39580) ||
       !rd(s->manager+0x5128,&owner,4) || owner!=handle ||
       !rd(s->manager+0x512c,&s->selected,4) || (s->selected!=UINT32_MAX && s->selected>31))
        return held("basic action manager owner/index");
    for(unsigned i=0;i<2;i++){
        unsigned index=8+i;uint64_t state=s->manager+0x28+0x130*index;
        if(!rd(s->manager+8+index,&s->enabled[i],1))return resource_held(s,local,i,0,"slot read");
        if(s->enabled[i]!=1)return resource_held(s,local,i,1,"slot enabled");
        if(!rd(state+0x10,&s->action_id[i],4))return resource_held(s,local,i,1,"state ID read");
        if(!rd(state+0x24,&s->action_enabled[i],4))return resource_held(s,local,i,3,"state value read");
        /* Native2507f4/24f990 sets readiness0 while the published local action
           cools down. Native2541f4 accepts remote readiness0 or1; descriptor
           enablement above remains independent. Charge states stay refused. */
        if(s->action_enabled[i]>1)return resource_held(s,local,i,7,"state value");
        if(!rd(s->manager+0x2628+0x158*index,s->descriptors[i],DESCRIPTOR_BYTES))
            return resource_held(s,local,i,7,"descriptor read");
        if(!descriptor(s->descriptors[i],index))return resource_held(s,local,i,15,"descriptor semantics");
        if(s->action_id[i]!=u32(s->descriptors[i]))return resource_held(s,local,i,15,"state ID mismatch");
    }
    /* Same native movement/child identities used by the retained action adapter.
       The existing actor binding supplies generation and component lifetime. */
movement_route:
    if(!rd(s->movement,s->movement_header,sizeof s->movement_header) ||
       u64(s->movement_header)!=MAIN(0x1c2e6b0) || u32(s->movement_header+8)!=handle ||
       u64(s->movement_header+16)!=actor || !pointer(s->action=u64(s->movement_header+32)) ||
       !rd(s->action,s->action_header,sizeof s->action_header) ||
       u64(s->action_header)!=MAIN(0x1c34c18) || !s->action_header[32] ||
       !pointer(s->resource=u64(s->action_header+24)) || !readable(s->resource,0x1c50) ||
       !rd(s->resource,s->resource_header,sizeof s->resource_header) ||
       !rd(s->action+0x1e0,&s->tags,8) || !pointer(s->tags) ||
       !rd(s->action+0x1e8,&s->tag_count,4) || !s->tag_count || s->tag_count>308 ||
       !readable(s->tags,(size_t)s->tag_count*16))return held("basic movement/action resource");
    if(queues && (!rd(s->kind+0x38,s->control_queue,sizeof s->control_queue) ||
       !queue_valid(s->control_queue,128,32,24,0x1058-0x38,0x10dc-0x38,0x10e0-0x38)))
        return held("basic actor event queue partition/capacity");
    if(queues && (!rd(s->action+0xfa0,s->movement_queue,sizeof s->movement_queue) ||
       !queue_valid(s->movement_queue,100,44,40,0x20fc-0xfa0,0x2164-0xfa0,0x2168-0xfa0)))
        return held("basic movement queue partition/capacity");
    return 1;
}
static int player_sample(uint64_t actor,uint32_t handle,int local,int queues,int living,PlayerSample *s){
    return player_sample_mode(actor,handle,local,queues,living,0,s);
}
static int arts_charge(unsigned index,ArtsResource *s){
    ArtsCharge *v=&s->charge;
    const XcxNativeEquippedArt *spec=xcx_native_equipped_art(index);
    if(!spec || s->readiness<2 || s->readiness>3)return held("Arts charged index/readiness bounds");
    v->selector=s->descriptor[0x72+s->readiness-2];
    if(v->selector!=spec->charge[s->readiness-2] || !v->selector || v->selector>17)
        return held("Arts charged selector bounds");
    /* Original24f990 indexes descriptor72/73 only for charge states2/3.
       Original2575cc initializes this exact BTL_DrBonus/Pt owner. The C++
       construction guard alone does not prove its table was loaded. */
    if(!rd(MAIN(0x1d55b28),v->got,sizeof v->got) ||
       v->got[0]!=MAIN(0x1f91868) || v->got[1]!=MAIN(0x1f91838) || v->got[2]!=MAIN(0x1c261e0) ||
       !rd(v->got[0],&v->ready,1) || !(v->ready&1) ||
       !rd(MAIN(0x20b09d0),&v->loaded,1) || v->loaded!=1 ||
       !rd(v->got[1],v->owner,sizeof v->owner) || v->owner[0]!=MAIN(0x1c261f0))
        return held("Arts charged table initialized owner");
    uint64_t table=v->owner[1];
    /* BDAT tables require only4-byte alignment; the Pt descriptor is at an
       unaligned byte offset. No pointer from the wire supplies these values. */
    if(table<0x10000 || table>=RT_ADDRESS_LIMIT-0x400 || (table&3) ||
       v->owner[3]!=table+0x18a || v->owner[5]!=UINT64_C(0x0000001100000001) ||
       !plat_mem_readable(table,0x30b) || !rd(table,v->header,sizeof v->header))
        return held("Arts charged table storage/range");
    if(v->header[0]!=0x54414442 || v->header[1]!=0x3004 ||
       v->header[2]!=6 || v->header[3]!=17 || v->header[4]!=1 ||
       v->header[6]!=0x184 || v->header[8]!=0x21e || v->header[9]!=12 ||
       v->header[10]!=0x2ea || v->header[11]!=33 ||
       !rd(table+0x184,v->columns,sizeof v->columns) ||
       !rd(table+0x2ea,v->names,sizeof v->names))
        return held("Arts charged table bounded metadata");
    static const unsigned char columns[9]={9,9,0,1,13,0,1,17,0};
    if(memcmp(v->columns,columns,sizeof columns) || v->names[0] ||
       u32(v->names+1)!=0x7533e22f || u32(v->names+17)!=0x4a4f7f92)
        return held("Arts charged table/Pt identity");
    /* Original3de5f0's preceding types9/1 have widths4/1; type1 reads
       unsigned Pt at row+5. Pin each supported selector's original cost. */
    unsigned expected=index==2?1:s->readiness;
    if(!rd(table+0x21e + (v->selector-1u)*12u+5u,&v->cost,1) || v->cost!=expected)
        return held("Arts charged table cost");
    return 1;
}
static int arts_resource(const PlayerSample *player,unsigned index,int recipient,int current_readiness,ArtsResource *s){
    const XcxNativeEquippedArt *spec=xcx_native_equipped_art(index);
    if(!spec)return held("Arts equipped index");
    uint64_t state=player->manager+0x28+0x130*index;
    if(!rd(player->manager+8+index,&s->enabled,1) || s->enabled!=1)
        return held("Arts requested slot enabled");
    if(!rd(state+0x10,&s->id,4) || s->id!=spec->id)
        return held("Arts requested state ID");
    /* A retained native SEND reuses its immutable reliable frame. The local
       action may already have consumed or changed this cooldown; resending
       does not execute it. Fresh SEND and recipient admission keep the check. */
    if(current_readiness && (!rd(state+0x24,&s->readiness,4) || s->readiness>3))
        return held("Arts requested cooldown state");
    if(!rd(player->manager+0x2628+0x158*index,s->descriptor,sizeof s->descriptor))
        return held("Arts requested descriptor read");
    const unsigned char *d=s->descriptor;
    if(u32(d)!=s->id || u16(d+0x1a)!=spec->family || u32(d+0x1c)!=spec->kind)
        return held("Arts requested descriptor identity/class");
    if(u16(d+0x26)!=spec->history || u16(d+0x74)!=spec->field74 || u16(d+0x76)!=spec->targets ||
       d[0x138]!=1 || d[0x139]!=spec->effect || d[0x13a]!=spec->actor_flag || d[0x13b])
        return held("Arts requested descriptor callback selectors");
    /* These newly admitted effects have additional native dispatch/range
       branches. Keep the exact captured route: spear0's direct hit factory,
       Art1's four-party radius and Art6's native self target. */
    if((index==0 && (d[0x84] || u16(d+0x78)!=12)) ||
       (index==1 && u16(d+0x78)!=500) || (index==6 && u16(d+0x78)))
        return held("Arts requested effect dispatch/range");
    /* Original254544 invokes24bb60 for this captured nonzero state byte.
       SEND only copies a native publication; it executes no recipient callback. */
    if(recipient && (!rd(state+0x35,&s->active_callback,1) || s->active_callback!=1))
        return held("Arts recipient active-state callback");
    if(current_readiness && s->readiness>=2){
        if(d[0x72]!=spec->charge[0] || d[0x73]!=spec->charge[1])
            return held("Arts charged descriptor selectors");
        /* SEND copies an original publication. Only the receiving actor's
           native callback consumes Pt; unrelated local cooldown state does not. */
        if(recipient && !arts_charge(index,s))return 0;
    }
    return 1;
}
static int end_held(const EndSample *s,const char *why){
    end_failure=*s;end_failed=1;return held(why);
}
static int end_component_held(const EndSample *s,unsigned index,const char *term){
    end_component_term=term;end_component_index=index;
    return end_held(s,"end action optional component cleanup");
}
static int end_component(const PlayerSample *player,EndSample *s,unsigned index){
    EndComponent *v=&s->cleanup[index];
    uint64_t *address=index?&s->component230:&s->component220;
    if(!rd(s->actor+(index?0x230:0x220),address,8))return end_component_held(s,index,"pointer read");
    s->component_reads|=(uint8_t)(1u<<index);
    if(!*address)return 1;
    uint64_t p=*address,head=p+(index?0xc0:0xf0);
    if(!pointer(p))return end_component_held(s,index,"pointer bounds");
    if(!rd(p,&v->vtable,8))return end_component_held(s,index,"vtable read");
    v->valid|=1;
    if(v->vtable!=(index?MAIN(0x1c327d0):MAIN(0x1c30978)))return end_component_held(s,index,"vtable");
    if(!rd(p+8,&v->handle,4))return end_component_held(s,index,"owner handle read");
    v->valid|=2;
    if(v->handle!=player->handle)return end_component_held(s,index,"owner handle");
    if(!rd(p+0x10,&v->actor,8))return end_component_held(s,index,"owner actor read");
    v->valid|=4;
    if(v->actor!=s->actor)return end_component_held(s,index,"owner actor");
    /* Native24c438 classifies these owned components as34/4a, then calls
       1bcf30/1dd5d0. Their empty-list paths never call either effect manager.
       V73 supplies the embedded sentinel and zero-count shapes below. The one
       captured nonempty230 route additionally validates its native effect and
       command producer; component220 stays empty. All fields join snapshots. */
    if(!rd(p+(index?0xb8:0xe8),&v->sentinel,8))return end_component_held(s,index,"sentinel read");
    v->valid|=8;
    if(v->sentinel!=head)return end_component_held(s,index,"sentinel");
    if(!rd(head,&v->next,8))return end_component_held(s,index,"next read");
    v->valid|=16;
    if(v->next!=head){
        const char *why=NULL;
        if(!index)return end_component_held(s,index,"nonempty next");
        if(!xcx_native_action_end_effect_sample(s->actor,player->handle,p,&s->effect,&why))
            return end_component_held(s,index,why?why:"effect230 prerequisites");
        if(s->effect.actor!=s->actor || s->effect.component!=p || s->effect.handle!=player->handle ||
           s->effect.next!=v->next || s->effect.sentinel!=v->sentinel)
            return end_component_held(s,index,"effect230 surrounding owner/list changed");
        v->previous=s->effect.previous;v->count=s->effect.node_count;v->valid|=32|64;
        return 1;
    }
    if(!rd(head+8,&v->previous,8))return end_component_held(s,index,"previous read");
    v->valid|=32;
    if(v->previous!=head)return end_component_held(s,index,"nonempty previous");
    if(!rd(p+(index?0x11c:0x22c),&v->count,4))return end_component_held(s,index,"count read");
    v->valid|=64;
    if(v->count)return end_component_held(s,index,"nonzero count");
    return 1;
}
static int end_sample(const PlayerSample *player,EndSample *s){
    /* The proven event1 branch has no selected action, cancels only the bounded
       effect route checked below, then queues native movement11. */
    s->actor=player->actor;s->mode=player->weapon_mode;s->selected=player->selected;
    if(s->mode>1)return end_held(s,"end action weapon mode");
    if(s->selected!=UINT32_MAX)return end_held(s,"end action selected action cleanup");
    if(!end_component(player,s,0) || !end_component(player,s,1))return 0;
    if(!rd(MAIN(0x1c32150)+0x310,&s->getter,8) || s->getter!=MAIN(0x1ce920) ||
       !rd(player->battle+0x25d8,&s->battle_index,4) || s->battle_index!=UINT32_MAX)
        return end_held(s,"end action battle cleanup index");
    if(!rd(s->actor+0x28e,&s->slot,2) || s->slot>3 ||
       !rd(MAIN(0x1df5950),&s->ready,1) || !(s->ready&1) ||
       !rd(MAIN(0x1df58d0)+0xc+0x14*s->slot,&s->party_handle,4) || s->party_handle!=player->handle)
        return end_held(s,"end action party slot ownership");
    if(!rd(MAIN(0x1dfc988),&s->history,8) || !pointer(s->history) ||
       !rd(s->history,&s->history_vtable,8) || s->history_vtable!=MAIN(0x1c262d0) ||
       !rd(s->history+8+0x30*s->slot,&s->history_state,4) || s->history_state==1)
        return end_held(s,"end action active history cleanup");
    return 1;
}
static int end_motion_sample(const PlayerSample *player,unsigned movement,EndSample *s){
    /* Original220670 resolves each non-FFFF movement before command11.
       Original3063c owns the int32 forward map and count at these offsets;
       original30c54 performs an unchecked category1 map lookup. Validate
       that native resource instead of inventing a weapon/movement pairing.
       Command11 does not use the returned value, including native -1 rows.
       The initialized owned resource and fixed flag/transition remain native. */
    s->motion_index=(uint16_t)movement;s->motion_resource=player->resource;
    if(movement==UINT16_MAX)return end_held(s,"end action sentinel movement unsupported");
    if(!rd(player->resource+0x1bb8,&s->motion_table,8) || !pointer(s->motion_table) ||
       !rd(player->resource+0x1bec,&s->motion_count,4) || !s->motion_count ||
       s->motion_count>UINT16_MAX+1u || movement>=s->motion_count ||
       !readable(s->motion_table,(size_t)s->motion_count*4) ||
       !rd(s->motion_table+(uint64_t)movement*4,&s->motion_value,4))
        return end_held(s,"end action owned motion map bounds/read");
    return 1;
}
static int defeat_sample(const PlayerSample *player,int send,DefeatSample *s){
    /* Original1ac500's open-world remote-party branch owns this transition.
       The initial route uses the observed idle manager and empty owned effect
       lists. No native cleanup is simulated or invoked by this admission. */
    /* The original 2f handlers for kind states 1 (fighting) and 2 (idle)
       both executed in coop_original_player_defeat_check; V128's guest died
       mid-fight in state 1 and its defeat was refused here. */
    if((player->kind_state!=1 && player->kind_state!=2) || player->weapon_mode>1 ||
       !rd(MAIN(0x1dc1620),&s->initialized,1) || !(s->initialized&1) ||
       !rd(MAIN(0x1dc1498)+0x180,&s->mode,4) || s->mode ||
       !rd(player->kind+0x13a0,&s->pending,4) || s->pending ||
       (!send && (!rd(player->kind+0x28,&s->optional,8) || s->optional)))
        return held("defeat native mode/kind branch");
    if(!rd(player->actor+0x28e,&s->slot,2) || s->slot>3 ||
       !rd(MAIN(0x1df5950),&s->party_ready,1) || !(s->party_ready&1) ||
       !rd(MAIN(0x1df58d0)+0xc+0x14*s->slot,&s->party_handle,4) ||
       s->party_handle!=player->handle ||
       !rd(MAIN(0x1df58d0)+0x14+0x14*s->slot,s->party,sizeof s->party) ||
       s->party[0]!=(unsigned)!send || s->party[1]!=(unsigned)send || s->party[2]!=1)
        return held("defeat native party ownership/state");
    if(!rd(player->kind+0x10e8+8+2*24,s->rules[0],24) ||
       !rd(player->kind+0x10e8+8+16*24,s->rules[1],24) ||
       s->rules[0][0]>1 || s->rules[1][0]!=(unsigned)send)
        return held("defeat native rule state");
    if(send)return player->hp==0?1:held("defeat source is not depleted");
    if(u32(player->control_queue+0x10e0-0x38))
        return held("defeat preceding native player queue not empty");
    /* Original1ac500 has the same bounded cleanup/command173 path in
       captured spear mode0 and rifle mode1. Keep the current mode coherent;
       weapon selection must not block an otherwise owned native defeat. */
    if(!end_sample(player,&s->cleanup))return 0;
    if(s->cleanup.history_state || !s->cleanup.component220 || !s->cleanup.component230 ||
       s->cleanup.cleanup[0].count || s->cleanup.cleanup[1].count)
        return held("defeat inactive history/empty owned cleanup");
    return 1;
}
static int sample(Cpu *c,const XcxNativeCombatContext *context,int end,int defeat,int defeat_movement,int toggle_index,int arts_index,unsigned followup,ActionSample *s){
    memset(s,0,sizeof *s);XcxLocalBackendStatus backend={0};const char *why=NULL;
    if(!c || c!=kern_cpu() || !c->thread || !xcx_native_player_flow_combat_inspect(c,&s->players,&why))
        return held(why?why:"basic owner Cpu/player binding");
    unsigned role=s->players.role;
    if(role!=context->local_peer || (role!=1 && role!=2) ||
       strcmp(cfg_get("XCX_NATIVE_SESSION"),role==1?"host":"guest") ||
       !(role==1?xcx_native_enemies_combat_binding(c,&s->enemy):xcx_native_enemy_receive_combat_binding(c,&s->enemy)) ||
       !s->enemy.ready || s->enemy.controller!=s->players.controller || s->enemy.session!=s->players.session ||
       (s->enemy.id>>48)!=1 || s->enemy.hp<xcx_native_enemy_hp_floor() || s->enemy.max_hp!=xcx_native_enemy_spec_max_hp() || s->enemy.hp>s->enemy.max_hp)
        return held("basic session/living enemy binding");
    if(!xcx_local_backend_status(&backend) || backend.faulted || backend.retired ||
       backend.owner_thread!=plat_thread_id() || backend.control.close_requested || backend.control.detached ||
       backend.control.provider.local_peer!=role || backend.control.provider.remote_peer!=3-role ||
       !pointer(backend.peer.object) || !pointer(backend.peer.control) ||
       !rd(backend.peer.object+0x40,s->child,sizeof s->child) ||
       s->child[0]!=context->child || s->child[1]!=context->child_control)
        return held("basic backend peer/child owner");
    s->backend=backend.backend.object;s->backend_control=backend.backend.control;
    s->peer=backend.peer.object;s->peer_control=backend.peer.control;s->owner=backend.owner_thread;
    s->local_peer=backend.control.provider.local_peer;s->remote_peer=backend.control.provider.remote_peer;
    int send=context->phase==XCX_NATIVE_COMBAT_SEND,queues=!context->retained_queue;
    /* Only the actor issuing a fresh action needs positive HP. The other
       player supplies ownership/resource identity, not an action consumer.
       An exact retained SEND is also historical: the reliable roster proves
       its immutable bytes, then RECEIVE/PRE checks the living recipient.
       Depletion never relaxes generation, component, resource or queue checks. */
    if(!player_sample(s->players.local_actor,s->players.local_handle,1,queues && send,
                      send && !context->retained_queue && defeat_movement<0,&s->local) ||
       !player_sample(s->players.remote_actor,s->players.remote_handle,0,queues && !send,
                      !send && defeat_movement<0,&s->remote))return 0;
    if(memcmp(s->local.descriptors,s->remote.descriptors,sizeof s->local.descriptors))
        return held("basic local/remote resource mismatch");
    if(defeat && !context->retained_queue &&
       !defeat_sample(send?&s->local:&s->remote,send,&s->defeat))return 0;
    if(arts_index>=0){
        int current_readiness=!(send && context->retained_queue);
        if(!arts_resource(&s->local,(unsigned)arts_index,0,current_readiness,&s->arts_resources[0]) ||
           !arts_resource(&s->remote,(unsigned)arts_index,!send && !context->retained_queue,current_readiness,&s->arts_resources[1]))return 0;
        if(memcmp(s->arts_resources[0].descriptor,s->arts_resources[1].descriptor,DESCRIPTOR_BYTES))
            return held("Arts local/remote resource mismatch");
        if(!send && !context->retained_queue){
            if(!xcx_native_action_arts_sample(s->remote.actor,s->remote.handle,s->enemy.actor,s->enemy.handle,
                    (unsigned)arts_index,&s->arts,&why))return held(why?why:"Arts recipient prerequisites");
            if(s->arts.weapon.actor!=s->remote.actor || s->arts.weapon.handle!=s->remote.handle ||
               s->arts.weapon.kind!=s->remote.kind || s->arts.weapon.weapon_mode!=s->remote.weapon_mode ||
               s->arts.target!=s->enemy.actor || s->arts.target_handle!=s->enemy.handle ||
               s->arts.index!=(unsigned)arts_index)return held("Arts recipient owner changed");
            for(unsigned i=0;i<4;i++){
                uint64_t actor=s->arts.party_actors[i];uint32_t handle=s->arts.party_handles[i];
                if(actor && !((actor==s->local.actor && handle==s->local.handle) ||
                              (actor==s->remote.actor && handle==s->remote.handle)))
                    return held("Arts party callback outside owned players");
            }
        }
    }
    /* SEND copies an owned original publication; it does not execute end
       cleanup. Its local effects may still be pending that native cleanup.
       RECEIVE and PRE each validate the actual recipient callback branch. */
    if(end>=0 && !send && !context->retained_queue &&
       (!end_sample(&s->remote,&s->end) || !end_motion_sample(&s->remote,(unsigned)end,&s->end)))return 0;
    /* A defeat's 2f movement is resolved by the recipient like an end
       movement; validate it in the remote actor's own motion map. */
    if(defeat_movement>=0 && !send && !context->retained_queue &&
       !end_motion_sample(&s->remote,(unsigned)defeat_movement,&s->end))return 0;
    if(followup && !send && !context->retained_queue){
        unsigned pending19=0;
        if(followup&XCX_NATIVE_FOLLOWUP_WEAPON){
            /* player_sample already validated every link and the full free
               partition. Count ALL outstanding19 nodes conservatively,
               including completed nodes still retained by the native queue. */
            const unsigned char *q=s->remote.control_queue;
            unsigned cursor=q[25],count=u32(q+0x10e0-0x38);
            for(unsigned i=0;i<count;i++){
                if(!cursor || cursor>128)return held("followup pending actor queue");
                const unsigned char *node=q+32*cursor;
                pending19+=u32(node)==0x19;cursor=node[25];
            }
            if(cursor)return held("followup pending actor queue tail");
        }
        if(!xcx_native_action_followup_sample(s->remote.actor,s->remote.handle,followup,pending19,&s->followup,&why))
            return held(why?why:"followup recipient prerequisites");
        if(s->followup.weapon.actor!=s->remote.actor || s->followup.weapon.handle!=s->remote.handle ||
           s->followup.weapon.kind!=s->remote.kind || s->followup.weapon.weapon_mode!=s->remote.weapon_mode)
            return held("followup recipient owner changed");
    }
    /* Only an isolated basic+7b group may enter original1aacf0 on a recipient.
       Its owned type7 weapons and party/UI route are sampled without mutation;
       the original handler owns the mode, visibility and UI changes. */
    if(!send && !context->retained_queue && toggle_index>=0 &&
       s->remote.weapon_mode!=(uint32_t)(toggle_index==8)){
        if(!xcx_native_action_weapon_sample(s->remote.actor,s->remote.handle,&s->weapon,&why))
            return held(why?why:"basic weapon toggle prerequisites");
        if(s->weapon.actor!=s->remote.actor || s->weapon.handle!=s->remote.handle ||
           s->weapon.kind!=s->remote.kind || s->weapon.weapon_mode!=s->remote.weapon_mode)
            return held("basic weapon toggle owner changed");
    }
    return 1;
}
static int authorize_checked(const XcxNativeCombatContext *context,const XcxNativeActionFrame *frame){
    if(!enabled())return held("native basic actions disabled");
    ActionSample before,after;Cpu *c=kern_cpu();
    int end=frame->count==2 && frame->events[0].subtype==2 && frame->events[0].event==1?frame->events[0].movement:-1;
    int defeat=xcx_native_action_frame_is_defeat(frame);
    int downed=!defeat && xcx_native_action_frame_is_downed(frame);
    /* The defeat and the downed-motion group both carry a current movement
       that the recipient resolves in its own motion map. */
    int defeat_movement=(defeat||downed)?frame->events[0].movement:-1;
    unsigned followup=xcx_native_action_frame_followup_mask(frame);
    int toggle_index=frame->count==2 && frame->events[0].subtype==2 && frame->events[0].event==0x2c &&
        (frame->events[0].parameter==8 || frame->events[0].parameter==9)?(int)frame->events[0].parameter:-1;
    int arts_index=frame->count==2 && frame->events[0].subtype==2 && frame->events[0].event==0x2c &&
        xcx_native_action_is_equipped_arts(frame->events[0].parameter)?(int)frame->events[0].parameter:-1;
    if(arts_index>=0)observed_index=(uint32_t)arts_index;
    if(!sample(c,context,end,defeat,defeat_movement,toggle_index,arts_index,followup,&before))return 0;
    int send=context->phase==XCX_NATIVE_COMBAT_SEND;
    const PlayerSample *source=send?&before.local:&before.remote;
    uint64_t id=send?before.players.local_id:before.players.remote_id;
    if((id>>48)!=context->sender_peer)return held("basic sender peer identity");
    int target_ready=source->target==before.enemy.handle;
    observed_mode=source->weapon_mode;observed_target=source->target;
    for(unsigned i=0;i<frame->count;i++){
        const XcxNativeActionEvent *event=&frame->events[i];observed_index=(uint32_t)event->parameter;
        if(event->actor_id!=id)return held("basic actor outside owned sender");
        if(event->subtype==3){
            if(event->target_id!=before.enemy.id && !(defeat && !event->target_id))
                return held("basic target outside owned enemy");
            /* The native retained target event may precede a newer live target.
               Its exact IDs and original reliable ordering supply authority. */
            target_ready=event->target_id!=0;
        }else if(downed && i+1<frame->count && event->subtype==2 && (event->event==0x17 || event->event==0x1b || event->event==0x38)){
            /* Native reaction motions. A defeated player emits them (V125/V127),
               and so does a living one: V69 manual sessions show the host
               sending the same group in combat at full HP. Requiring zero HP
               held that reliable SEND forever and stalled every later host
               message. The shared movement is resolved in the recipient's
               motion map above; the original remote handler owns the effect. */
        }else if(defeat && !i && event->subtype==2 && event->event==0x2f){
            /* Exact captured2f/7b order and optional target tail were decoded;
               the original reader and native remote handler execute them. */
        }else if(event->subtype==2 && event->event==0x2c && (event->parameter==8 || event->parameter==9)){
            if(!context->retained_queue && !target_ready)return held("basic action target not established");
            if(!send && !context->retained_queue && source->weapon_mode!=(event->parameter==8) &&
               (toggle_index<0 || i || !before.weapon.actor))
                return held("basic weapon toggle needs isolated group");
        }else if(arts_index>=0 && !i && event->subtype==2 && event->event==0x2c &&
                 event->parameter==(uint64_t)arts_index){
            if(!context->retained_queue && !target_ready)return held("Arts action target not established");
            /* Exactly one equipped Art followed by7b. The original
               remote handler owns history/timing/notifications and rendering;
               the separate native damage route remains authoritative. */
        }else if(followup && i+1<frame->count){
            /* The complete separate form is already decoded: one each of
               19/0,5f/2,70/0 at most. The original common controller owns
               weapon requests, proc updates and the invisible-party return. */
        }else if(end>=0 && !i && event->subtype==2 && event->event==1 && !event->parameter && event->movement==end){
            /* Exactly end1/0 then7b/0 with a matching native movement.
               The owned recipient motion map supplies its bounds above.
               A historical SEND is rechecked against fresh recipient state
               at RECEIVE/PRE; its source may have resumed combat meanwhile. */
        }else if(event->subtype==2 && event->event==0x7b && !event->parameter && i &&
                 (i+1==frame->count || (defeat && i==1))){
            /* Native1924e0 uses the original terminal marker to release the
               preceding remote queue. It supplies no actor/target authority. */
        }else return held("basic unsupported native event");
    }
    if(!sample(c,context,end,defeat,defeat_movement,toggle_index,arts_index,followup,&after) || memcmp(&before,&after,sizeof before))
        return held("basic owned snapshot changed");
    refusal="native basic action admitted";return 1;
}
/* EXPERIMENT, native_admission = relaxed only (default strict). When the
   strict gameplay authority refuses, this structural contract alone decides:
   bound session/role/backend child, sender peer and owned player identities,
   live player actor/component/battle/kind/movement routes (generation-checked
   headers), native event/movement queue partitions with free capacity, the
   owned enemy for every nonzero target, a manager slot bound for event 2c,
   and every movement resolved inside the recipient's own motion map (the
   native handler indexes that map unchecked). Gameplay preconditions (HP,
   kind state, weapon mode, selected-action cleanup, effect lists, Arts
   descriptors/cooldowns, event whitelists) are not required. */
static int relaxed_enabled(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static unsigned relaxed_logged;
static int relaxed_structural(const XcxNativeCombatContext *context,const XcxNativeActionFrame *frame){
    static ActionSample s;memset(&s,0,sizeof s);XcxLocalBackendStatus backend={0};const char *why=NULL;Cpu *c=kern_cpu();
    if(!enabled())return held("native basic actions disabled");
    if(!c || !c->thread || !xcx_native_player_flow_combat_inspect(c,&s.players,&why))
        return held(why?why:"relaxed player binding");
    unsigned role=s.players.role;
    if(role!=context->local_peer || (role!=1 && role!=2) || strcmp(cfg_get("XCX_NATIVE_SESSION"),role==1?"host":"guest"))
        return held("relaxed session role");
    int enemy=(role==1?xcx_native_enemies_combat_binding(c,&s.enemy):xcx_native_enemy_receive_combat_binding(c,&s.enemy)) &&
        s.enemy.ready && s.enemy.controller==s.players.controller && s.enemy.session==s.players.session && (s.enemy.id>>48)==1;
    if(!xcx_local_backend_status(&backend) || backend.faulted || backend.retired ||
       backend.owner_thread!=plat_thread_id() || backend.control.close_requested || backend.control.detached ||
       backend.control.provider.local_peer!=role || backend.control.provider.remote_peer!=3-role ||
       !pointer(backend.peer.object) || !pointer(backend.peer.control) ||
       !rd(backend.peer.object+0x40,s.child,sizeof s.child) ||
       s.child[0]!=context->child || s.child[1]!=context->child_control)
        return held("relaxed backend peer/child owner");
    int send=context->phase==XCX_NATIVE_COMBAT_SEND,fresh=!context->retained_queue;
    uint64_t id=send?s.players.local_id:s.players.remote_id;
    if((id>>48)!=context->sender_peer)return held("relaxed sender peer identity");
    if(!player_sample_mode(s.players.local_actor,s.players.local_handle,1,fresh && send,0,1,&s.local) ||
       !player_sample_mode(s.players.remote_actor,s.players.remote_handle,0,fresh && !send,0,1,&s.remote))return 0;
    uint64_t other=send?s.players.remote_id:s.players.local_id;
    for(unsigned i=0;i<frame->count;i++){
        const XcxNativeActionEvent *event=&frame->events[i];
        /* The sender's player, or records its native code queued about the
           recipient's own player (resolved in that actor's motion map). */
        int about_recipient=event->actor_id==other && (other>>48)==3u-context->sender_peer;
        if(event->actor_id!=id && !about_recipient)return held("relaxed actor outside owned players");
        if(event->subtype==3){
            if(event->target_id && (!enemy || event->target_id!=s.enemy.id)) {
                /* V86 manual wipe: right after a world reset the host targets
                   its newly spawned enemy before the guest has received that
                   object. Refusing it wedged the reliable stream, and with it
                   the very publication that creates the enemy on the guest.
                   On the guest only, and only while it has no ready received
                   enemy (its receiver restarted), admit a target in the host's
                   own object namespace that is neither player; the original
                   receiver resolves the ID itself, as it already does for
                   retained targets. A target differing from a ready enemy
                   stays refused as forged. */
                /* Step 3: with several shared enemies the target may be one the
                   guest has not created yet (it arrives later as type4). */
                int multi=xcx_native_enemy_slots()>1;
                /* Several shared enemies: the sender's own outbound action too
                   (V137: the guest refused its own SEND, holding its stream). */
                int pending=(!send || multi) && (!enemy || multi) && (role==2 || multi) &&
                    context->sender_peer==(send?role:3u-role) && (event->target_id>>48)==1 &&
                    event->target_id!=s.players.local_id && event->target_id!=s.players.remote_id;
                if(!pending)return held("relaxed target outside owned enemy");
                static uint64_t last_pending;
                if(last_pending!=event->target_id) {
                    last_pending=event->target_id;
                    rt_log("native relaxed admission: host target %llx is not the guest's received enemy %llx (ready %d); admitted as a pending host identity",
                        (unsigned long long)event->target_id,(unsigned long long)s.enemy.id,enemy);
                }
            }
            continue;
        }
        if(event->subtype!=2)return held("relaxed record subtype");
        if(event->event==0x2c && event->parameter>31)return held("relaxed 2c manager slot bounds");
        if(event->movement==UINT16_MAX)return held("relaxed sentinel movement");
        if(!send && fresh && !end_motion_sample(about_recipient?&s.local:&s.remote,event->movement,&s.end))return 0;
    }
    return 1;
}
static int authorize_guarded(void *unused,const XcxNativeCombatContext *context,const XcxNativeActionFrame *frame,
    const unsigned char *bytes,size_t size){
    (void)unused;(void)bytes;(void)size;observed_mode=observed_index=observed_target=0;
    memset(&resource_failure,0,sizeof resource_failure);
    memset(&end_failure,0,sizeof end_failure);end_failed=0;end_component_term=NULL;end_component_index=0;
    int result=authorize_checked(context,frame);unsigned role=(unsigned)context->local_peer-1;
    if(!result && relaxed_enabled() && strcmp(refusal,"native basic actions disabled")){
        const char *strict=refusal;
        if(relaxed_structural(context,frame)){
            result=1;refusal="native basic action relaxed admission";
            static unsigned last_sequence[4]={UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
            unsigned phase=context->phase&3;
            if(!context->retained_queue && last_sequence[phase]!=context->sequence && relaxed_logged<400){
                relaxed_logged++;last_sequence[phase]=context->sequence;
                char events[8*24]={0};size_t at=0;
                for(unsigned i=0;i<frame->count && i<8 && at<sizeof events-24;i++)
                    at+=(size_t)snprintf(events+at,sizeof events-at,"%s%u:%x/%llx/%u",i?",":"",frame->events[i].subtype,
                        frame->events[i].event,(unsigned long long)frame->events[i].parameter,frame->events[i].movement);
                rt_log("native relaxed admission: ms %llu role %s phase %u sequence %u retained %u strict-reason %s events %s; structural contract only (experiment)",
                    (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,
                    context->retained_queue,strict,at?events:"none");
            }
        }else{
            static unsigned structural_logged;
            if(structural_logged<64){structural_logged++;
                rt_log("native relaxed refusal: ms %llu role %s phase %u sequence %u strict-reason %s structural-reason %s; experiment keeps this refusal",
                    (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,strict,refusal);}
        }
    }
    if(role>1 || !strcmp(refusal,"native basic actions disabled"))return result;
    /* A refused inbound reliable message is never acknowledged, so the
       sender's native layer retransmits it and every later message waits
       behind it. Name a sequence that keeps failing; refusals stay refusals. */
    if(!result && context->phase==XCX_NATIVE_COMBAT_RECEIVE){
        if(wedge.role!=role+1 || wedge.sequence!=context->sequence){
            wedge.role=role+1;wedge.sequence=context->sequence;wedge.count=0;
        }
        if(++wedge.count==32 && wedge.reported<4){
            wedge.reported++;
            rt_log("native reliable receive wedge: ms %llu role %s sequence %u refused %u times reason %s; sender retransmission blocks later reliable traffic",
                (unsigned long long)plat_now_ms(),role?"guest":"host",context->sequence,wedge.count,refusal);
        }
    }
    if(result){
        if(!context->retained_queue && context->phase!=XCX_NATIVE_COMBAT_RECEIVE && admitted[role]<256){
            admitted[role]++;
            rt_log("native basic action admitted: ms %llu role %s phase %u sequence %u events %u followup-mask %x; native dispatch owns effects and reliable replay suppression",
                (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,frame->count,
                xcx_native_action_frame_followup_mask(frame));
        }
    }else if(refused[role]<8){
        for(unsigned i=0;i<refused[role];i++)if(!strcmp(reported[role][i],refusal))return result;
        reported[role][refused[role]++]=refusal;
        /* Name every event of the refused frame so a new native form is
           identified from the first log instead of a guess. */
        char events[8*24]={0};size_t at=0;
        for(unsigned i=0;i<frame->count && i<8 && at<sizeof events-24;i++)
            at+=(size_t)snprintf(events+at,sizeof events-at,"%s%u:%x/%llx/%u",i?",":"",frame->events[i].subtype,
                frame->events[i].event,(unsigned long long)frame->events[i].parameter,frame->events[i].movement);
        rt_log("native basic action refused: ms %llu role %s phase %u sequence %u retained %u first-reason %s mode %u index %u selected-target %08x events %s; no native writes",
            (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,context->retained_queue,
            refusal,observed_mode,observed_index,observed_target,at?events:"none");
        if(resource_failure.term)
            rt_log("native basic action resource refusal: term %s local %u slot %u valid %x actor %llx manager %llx enabled %u state-id %u state-value %u descriptor-id %u class %u kind %u field74 %u field76 %u field138 %u field139 %u; cached guard values only",
                resource_failure.term,resource_failure.local,resource_failure.slot,resource_failure.valid,
                (unsigned long long)resource_failure.actor,(unsigned long long)resource_failure.manager,
                resource_failure.enabled,resource_failure.state_id,resource_failure.state_value,
                resource_failure.id,resource_failure.resource_class,resource_failure.kind,
                resource_failure.field74,resource_failure.field76,resource_failure.field138,resource_failure.field139);
        if(end_failed){
            const EndComponent *v=&end_failure.cleanup[end_component_index];
            rt_log("native end action refusal: actor %llx mode %u selected %u component220 %llx component230 %llx battle-getter %llx battle-index %u slot %u party-ready %u party-handle %08x history %llx history-vtable %llx history-state %u cleanup-term %s cleanup-index %u pointer-read-mask %x cleanup-valid %x vtable %llx owner %08x owner-actor %llx sentinel %llx next %llx previous %llx count %u; cached guard values only",
                (unsigned long long)end_failure.actor,end_failure.mode,end_failure.selected,
                (unsigned long long)end_failure.component220,(unsigned long long)end_failure.component230,
                (unsigned long long)end_failure.getter,end_failure.battle_index,end_failure.slot,end_failure.ready,
                end_failure.party_handle,(unsigned long long)end_failure.history,
                (unsigned long long)end_failure.history_vtable,end_failure.history_state,
                end_component_term?end_component_term:"none",end_component_index,end_failure.component_reads,v->valid,
                (unsigned long long)v->vtable,v->handle,(unsigned long long)v->actor,
                (unsigned long long)v->sentinel,(unsigned long long)v->next,(unsigned long long)v->previous,v->count);
            if(end_failure.motion_resource)
                rt_log("native end motion map refusal: resource %llx table %llx count %u index %u value %d; cached guard values only",
                    (unsigned long long)end_failure.motion_resource,(unsigned long long)end_failure.motion_table,
                    end_failure.motion_count,(unsigned)end_failure.motion_index,end_failure.motion_value);
        }
    }
    return result;
}
/* Passthrough (experimental): the guarded authority still runs and keeps its
   bookkeeping; a gameplay refusal is logged and the frame goes to the original
   multiplayer handlers. A disabled feature still refuses. The admission
   wrapper already checked framing, peer direction and ID namespaces. */
static int authorize(void *unused,const XcxNativeCombatContext *context,const XcxNativeActionFrame *frame,
    const unsigned char *bytes,size_t size){
    int accepted=authorize_guarded(unused,context,frame,bytes,size);
    static unsigned notes;
    if(accepted!=1 && strcmp(refusal,"native basic actions disabled") && xcx_native_passthrough_note(&notes,"player action authority",refusal))accepted=1;
    return accepted;
}
void rt_native_action_register(void){
    if(enabled() && xcx_native_action_set_authority(authorize,NULL)){
        rt_log("native basic actions: owned target, basic8/9 and equipped Arts0/1/2/6/7 admission enabled; original native handlers only");
        if(relaxed_enabled()){
            xcx_native_action_set_relaxed(1);
            rt_log("native admission EXPERIMENT relaxed: framed player action groups and structural-only runtime admission; gameplay preconditions not required");
        }
    }
}
