#include "coop_native_action_followup.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *out,size_t size){return p>=0x10000 && p<RT_ADDRESS_LIMIT && size<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,size);}
static uint32_t word(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t address(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static int once(uint64_t actor,uint32_t handle,unsigned mask,unsigned pending19,
    XcxNativeActionFollowupSample *s,const char **why){
    memset(s,0,sizeof *s);s->mask=mask;s->pending19=pending19;
    if(!mask || (mask&~7u) || pending19>24 ||
       !xcx_native_action_weapon_sample(actor,handle,&s->weapon,why))return 0;
    /* Reuse the proven type7 weapon generations and exact foot party selector.
       The shared native controller uses the same actor slot for19/5f/70. */
    if(s->weapon.actor!=actor || s->weapon.handle!=handle ||
       !rd(actor+0x28e,&s->slot,2) || s->slot>3 || s->slot!=s->weapon.party_slot ||
       !rd(MAIN(0x1df5950),&s->party_ready,1) || !(s->party_ready&1) ||
       !rd(MAIN(0x1df58d0),s->party,sizeof s->party) || word(s->party+0xc+20*s->slot)!=handle)
        return held(why,"followup current party owner/slot");
    if((mask&XCX_NATIVE_FOLLOWUP_VISIBLE) && s->party[0x15+20*s->slot])
        return held(why,"followup70 visible recipient path");
    if(mask&XCX_NATIVE_FOLLOWUP_WEAPON){
        s->reserved=pending19+8;
        for(unsigned i=0;i<2;i++){
            const XcxNativeActionWeaponEntry *w=&s->weapon.weapons[i];XcxNativeFollowupChild *v=&s->children[i];
            if(!pointer(w->kind) || !rd(w->kind,v->kind_header,sizeof v->kind_header) ||
               address(v->kind_header)!=MAIN(0x1c30230) || word(v->kind_header+8)!=w->handle ||
               address(v->kind_header+16)!=w->actor ||
               !rd(MAIN(0x1c30230)+0x10,v->kind_getters,sizeof v->kind_getters) ||
               v->kind_getters[0]!=MAIN(0x1b060c) || v->kind_getters[1]!=MAIN(0x1b0614) || v->kind_getters[2]!=MAIN(0x1b061c) ||
               !rd(w->kind+0x10f8,&v->effect_owner,8) || v->effect_owner!=w->actor ||
               !rd(w->kind+0x1100,&v->accessory,8) || v->accessory)
                return held(why,"followup19 weapon kind/effect ownership");
            if(!rd(w->actor+0x1f8,&v->movement,8) || !pointer(v->movement) ||
               !rd(v->movement,v->movement_header,sizeof v->movement_header) ||
               address(v->movement_header)!=MAIN(0x1c2f440) || word(v->movement_header+8)!=w->handle ||
               address(v->movement_header+16)!=w->actor)
                return held(why,"followup19 weapon movement owner");
            v->child=address(v->movement_header+32);
            if(!pointer(v->child) || !rd(v->child,v->child_header,sizeof v->child_header) ||
               address(v->child_header)!=MAIN(0x1c39390) ||
               v->child_header[0x20]!=1 || !rd(MAIN(0x1c39390)+0x48,&v->request_entry,8) ||
               v->request_entry!=MAIN(0x24af94) ||
               (i && (v->child==s->children[0].child || v->movement==s->children[0].movement)))
                return held(why,"followup19 owned ready child");
            /* child+8 is an opaque resource pointer in the captured native
               header, not a movement backlink. Ownership is the current
               generation-bound weapon -> owned movement -> child route;
               both complete snapshots retain and compare the opaque bytes. */
            if(!rd(v->child+0x274,v->queue,sizeof v->queue) ||
               !xcx_native_action_followup_queue(v->queue,sizeof v->queue,s->reserved))
                return held(why,"followup19 child queue capacity/partition");
        }
    }
    if(mask&XCX_NATIVE_FOLLOWUP_PROC){
        /* Original9511c publishes this initialized singleton. Original96e30
           returns for an inactive row; it does not need a mission bootstrap.
           Its only reached slot is actor.slot and its only selector is2. */
        if(!rd(MAIN(0x1e0b150),&s->proc,8) || !pointer(s->proc) ||
           !rd(s->proc,&s->proc_vtable,8) || s->proc_vtable!=MAIN(0x1c26460) ||
           !rd(s->proc+0x10b8,&s->proc_selected,4) ||
           !rd(s->proc+8+(uint64_t)s->slot*0x410,s->proc_row,sizeof s->proc_row))
            return held(why,"followup5f initialized proc row");
    }
    return 1;
}
int xcx_native_action_followup_sample(uint64_t actor,uint32_t handle,unsigned mask,
    unsigned pending19,XcxNativeActionFollowupSample *out,const char **why){
    XcxNativeActionFollowupSample first,second;
    if(why)*why="followup snapshot unavailable";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!once(actor,handle,mask,pending19,&first,why) || !once(actor,handle,mask,pending19,&second,why))return 0;
    if(memcmp(&first,&second,sizeof first))return held(why,"followup owner/queue/proc changed");
    *out=first;if(why)*why=NULL;return 1;
}
