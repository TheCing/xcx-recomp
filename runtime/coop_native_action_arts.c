#include "coop_native_action_arts.h"
#include "coop_native_action_equipped.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int finite32(uint32_t bits){return (bits&0x7fffffffu)<0x7f800000u;}
static uint64_t resolve(uint32_t h){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*24+(h&0x80000000u?0x1a028:0);
    return rd(slot+0x20,&generation,4) && generation==(h&0x7ffffu) &&
        rd(slot+0x10,&actor,8) && pointer(actor)?actor:0;
}
static int got(uint64_t at,uint64_t expected){uint64_t v;return rd(MOD_MAIN_BASE+at,&v,8) && v==MOD_MAIN_BASE+expected;}

static int history(XcxNativeActionArtsSample *s,const char **why){
    uint64_t vt;
    /* Original8a340 (sole caller254494) returns0 before any write when
       (old|new)>7 or the class mask lacks old; the caller then skips only the
       metadata B0 combo bits at2544e0 and the Art continues. The live V59
       manual run refused a remote spear Art here, leaving the reliable packet
       unacknowledged and wedging the native stream. Proven row states active0
       and active1 (bounded combat counters, same UI route) and a denied mask
       are therefore admitted; other values stay held. */
    if(!got(0x1d556b8,0x1dfc988) || !rd(MAIN(0x1dfc988),&s->history,8) || !pointer(s->history) ||
       !rd(s->history,&vt,8) || vt!=MAIN(0x1c262d0) ||
       !rd(s->history+8+0x30,&s->history_active,4) || s->history_active>1 ||
       !rd(s->history+8+0x30+8,s->history_class,sizeof s->history_class) ||
       s->history_class[0]>7 || s->history_class[1]>7 || s->history_class[2]>7 ||
       !rd(s->history+8+0x30+0x14,&s->history_flags,4) || (s->history_flags&~0xffffu) ||
       !rd(s->history+0xc8+0x118*s->new_history_class,&s->class_mask,4))
        return held(why,"Arts history row bounds");
    s->transition_allowed=(s->class_mask>>s->history_class[0])&1u;
    /* Original8a340 leaves all-zero triples' old bits untouched, and updates
       other triples using new/current/previous classes. Keep its projection
       as an observation. Original254498 maps combinations only into metadata
       B0 bits12..15, separate from the factory's low-byte0x30 exceptions. */
    s->projected_flags=s->history_flags;
    for(unsigned i=0;i<16;i++){
        uint8_t *r=s->combo[i];
        if(!rd(s->history+0x988+0x110*i,r,3) || r[0]>7 || r[1]>7 || r[2]>7)
            return held(why,"Arts history combination bounds");
        if(!(r[0]|r[1]|r[2]))continue;
        unsigned match=(!r[0] || r[0]==s->new_history_class) && (!r[1] || r[1]==s->history_class[0]) &&
            (!r[2] || r[2]==s->history_class[1]);
        s->projected_flags=(s->projected_flags&~(1u<<i))|(match<<i);
    }
    return 1;
}

static int globals(XcxNativeActionArtsSample *s,const char **why){
    uint8_t guard,mode_ready;uint64_t vt,game_vt[3];
    if(!got(0x1d54eb0,0x1dc1620) || !got(0x1d54eb8,0x1dc1498) ||
       !rd(MAIN(0x1dc1620),&guard,1) || !(guard&1) ||
       !rd(MAIN(0x1dc1498),game_vt,sizeof game_vt) ||
       game_vt[0]!=MAIN(0x1c29128) || game_vt[1]!=MAIN(0x1c29160) || game_vt[2]!=MAIN(0x1c29190) ||
       !rd(MAIN(0x1dc1498)+0x180,&s->game_state,4) ||
       !got(0x1d555f8,0x1dfb600) || !got(0x1d55608,0x1dfb5c8) ||
       !rd(MAIN(0x1dfb600),&mode_ready,1) || !(mode_ready&1) ||
       !rd(MAIN(0x1dfb5c8)+0x26,s->mode_counters,sizeof s->mode_counters))
        return held(why,"Arts initialized game/mode globals");
    /* V75 observes state0, so original95b64 calls original974c0. State1
       naturally skips that scan; other states scan. Neither path is replaced
       here and active rows retain the original callback's natural refusal. */
    if(!got(0x1d55738,0x1e0b150) || !rd(MAIN(0x1e0b150),&s->proc,8) || !pointer(s->proc) ||
       !rd(s->proc,&vt,8) || vt!=MAIN(0x1c26460) ||
       !rd(s->proc+0x10b0,&s->probability[0],4) || s->probability[0]>100 ||
       !rd(s->proc+0x10bc,&s->probability[1],4) || s->probability[1]>100)
        return held(why,"Arts native proc manager/probability");
    for(unsigned slot=0;slot<4;slot++){
        uint64_t row=s->proc+8+0x410*slot;
        if(!rd(row,&s->proc_active[slot],4) || s->proc_active[slot]>1 ||
           !rd(row+8,&s->proc_current[slot],4) || s->proc_current[slot])
            return held(why,"Arts proc active modifier index");
        for(unsigned i=0;i<16;i++)if(!rd(row+0x14+0x28*(i+1)+0x20,&s->proc_states[slot][i],4) ||
                                     s->proc_states[slot][i]>4)
            return held(why,"Arts proc state bounds");
    }
    static const uint16_t events[3]={3,20,21},indices[3]={3,14,15},definitions[3]={7,58,61},kinds[3]={1,1,2};
    unsigned found[3]={0};
    for(unsigned i=1;i<=16;i++){
        unsigned char raw[0x28];
        if(!rd(s->proc+8+0x410+0x14+0x28*i,raw,sizeof raw))return held(why,"Arts notification row read");
        for(unsigned j=0;j<3;j++)if(u16(raw)==events[j]){
            XcxNativeActionArtsProcRow *r=&s->notifications[j];
            if(i!=indices[j] || found[j]++ || u16(raw+2)!=definitions[j] || u16(raw+6)!=kinds[j] ||
               raw[0xe]>100 || raw[0x14]>1)return held(why,"Arts supported notification definition");
            r->event=u16(raw);r->definition=u16(raw+2);r->kind=u16(raw+6);r->cooldown=u16(raw+0xc);
            r->chance=raw[0xe];r->requires_engagement=raw[0x14];
        }
    }
    if(!found[0] || !found[1] || !found[2])return held(why,"Arts missing notification definition");
    if(!rd(MAIN(0x1e0cc38),&s->combat,8) || !pointer(s->combat) ||
       !rd(s->combat,&vt,8) || vt!=MAIN(0x1c257b8) ||
       !rd(s->combat+0x334,&s->combat_gate,1) || s->combat_gate>1)
        return held(why,"Arts native combat singleton");
    return 1;
}

static int height(uint64_t actor,XcxNativeActionArtsSample *s,const char **why){
    uint64_t vt;uint32_t self,y,dirty;uint8_t type;unsigned char header[24],matrix[48];
    if(!pointer(s->target) || resolve(s->target_handle)!=s->target || s->target==actor ||
       !rd(s->target+0xb4,&type,1) || type!=5 || !rd(s->target+0x130,&self,4) || self!=s->target_handle ||
       !rd(s->target+0x1f0,&s->model,8))return held(why,"Arts current target generation/type/model");
    /* The original absent-model return was executed in the queued Arts proof. */
    if(!s->model)return 1;
    if(!pointer(s->model) || !rd(s->model,header,sizeof header) || u64(header)!=MAIN(0x1c2f588) ||
       u32(header+8)!=s->target_handle || u64(header+16)!=s->target ||
       !rd(s->model+0x1b00,&s->bone_index,4) || !rd(s->model+0x1ac0,&s->core,8) || !pointer(s->core) ||
       !rd(s->core,&vt,8) || vt!=MAIN(0x1c25100) || !rd(s->core+0xc8,&s->cache,8) || !pointer(s->cache) ||
       !rd(s->cache,&vt,8) || vt!=MAIN(0x1c94fe8) || !rd(s->cache+0x18,&s->descriptor,8) || !pointer(s->descriptor) ||
       !rd(s->descriptor,&vt,8) || vt!=MAIN(0x1c95050) || !rd(s->descriptor+0x38,&s->bone_count,4) ||
       !s->bone_count || s->bone_count>1024 || s->bone_index>=s->bone_count ||
       !rd(s->cache+0x50,&s->world,8) || !pointer(s->world) || !rd(s->cache+0xf8,&s->dirty,8) || !pointer(s->dirty))
        return held(why,"Arts bounded owned target height route");
    unsigned bit=s->bone_count+s->bone_index;
    if(!rd(s->dirty+4*(bit/32),&dirty,4) || (dirty&(1u<<(bit%32))) ||
       !rd(s->world+48*s->bone_index,matrix,sizeof matrix) || !finite32(u32(matrix+4)) ||
       !rd(actor+0x54,&y,4) || !finite32(y) || !rd(s->target+0x54,&y,4) || !finite32(y))
        return held(why,"Arts clean finite native height input");
    return 1;
}

static int party_targets(XcxNativeActionArtsSample *s,const char **why){
    uint8_t ready,type;uint32_t self,xyz[3];
    if(!rd(MAIN(0x1df5950),&ready,1) || !(ready&1))return held(why,"Arts party callback not initialized");
    /* Original24f404 scans exactly four slots. Original175504 chooses the
       foot handle at+c when enabled(+16), otherwise the alternate at+10.
       Read positions for finite range arithmetic without freezing movement. */
    for(unsigned i=0;i<4;i++){
        uint64_t row=MAIN(0x1df58d0)+20*i;
        if(!rd(row+0x16,&s->party_enabled[i],1) || s->party_enabled[i]>1 ||
           !rd(row+(s->party_enabled[i]?0xc:0x10),&s->party_handles[i],4))
            return held(why,"Arts party callback selector/handle");
        uint32_t h=s->party_handles[i];
        if(!h)continue;
        uint64_t a=resolve(h);s->party_actors[i]=a;
        if(!a || !rd(a+0x130,&self,4) || self!=h || !rd(a+0xb4,&type,1) || type!=2 ||
           !rd(a+0x50,xyz,sizeof xyz) || !finite32(xyz[0]) || !finite32(xyz[1]) || !finite32(xyz[2]))
            return held(why,"Arts party callback current finite player");
    }
    return 1;
}

static int once(uint64_t actor,uint32_t handle,uint64_t target,uint32_t target_handle,unsigned index,
                XcxNativeActionArtsSample *s,const char **why){
    uint32_t flags;uint8_t visible,enabled;
    memset(s,0,sizeof *s);s->target=target;s->target_handle=target_handle;s->index=index;
    const XcxNativeEquippedArt *spec=xcx_native_equipped_art(index);
    if(!spec || !xcx_native_action_weapon_sample(actor,handle,&s->weapon,why))return 0;
    s->new_history_class=spec->history;
    if(!rd(actor+0xd0,&flags,4) || !(flags&0x40) || (flags&(1u<<16)) ||
       s->weapon.party_slot!=1 || s->weapon.weapon_mode>1 ||
       !rd(MAIN(0x1df58d0)+0x15+20,&visible,1) || visible ||
       !rd(MAIN(0x1df58d0)+0x16+20,&enabled,1) || enabled!=1)
        return held(why,"Arts remote recipient/party/weapon mode");
    /* Original24f730 evaluates distance before the self-target shortcut.
       Observe finite source inputs even when the optional enemy model is
       absent. Position changes between samples do not alter ownership. */
    if(spec->targets==2 || spec->targets==3){
        uint32_t xyz[3];
        if(!rd(actor+0x50,xyz,sizeof xyz) || !finite32(xyz[0]) || !finite32(xyz[1]) || !finite32(xyz[2]))
            return held(why,"Arts immediate callback finite source");
    }
    /* Original queued2c calls1aacf0 when the weapon family needs a toggle.
       It owns the mode/weapon visibility/UI transition before indexed start.
       weapon_sample above validates both type7 owners and that UI route. */
    if(!history(s,why) || !globals(s,why) || !height(actor,s,why))return 0;
    if(spec->targets==2 && !party_targets(s,why))return 0;
    if(resolve(handle)!=actor || resolve(target_handle)!=target)return held(why,"Arts generation changed");
    return 1;
}
int xcx_native_action_arts_sample(uint64_t actor,uint32_t handle,uint64_t target,uint32_t target_handle,
    unsigned index,XcxNativeActionArtsSample *out,const char **why){
    XcxNativeActionArtsSample first,second;
    if(why)*why="Arts recipient snapshot unavailable";
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!once(actor,handle,target,target_handle,index,&first,why) ||
       !once(actor,handle,target,target_handle,index,&second,why))return 0;
    if(memcmp(&first,&second,sizeof first))return held(why,"Arts owned snapshot changed");
    *out=first;if(why)*why=NULL;return 1;
}
