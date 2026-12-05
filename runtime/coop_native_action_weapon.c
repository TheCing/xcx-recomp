#include "coop_native_action_weapon.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static int held(const char **why,const char *term){if(why)*why=term;return 0;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}

/* Same native bank/index/generation representation as original1a2dc. */
static uint64_t resolve(uint32_t handle){
    uint8_t ready;uint32_t generation;uint64_t actor;
    if(!(handle&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t slot=MAIN(0x1dc1868)+(uint64_t)((handle>>19)&0xfff)*24;
    if(handle&0x80000000u)slot+=0x1a028;
    return rd(slot+0x20,&generation,4) && generation==(handle&0x7ffffu) &&
        rd(slot+0x10,&actor,8) && pointer(actor)?actor:0;
}
/* Original176820 compares a nonnegative handle by generation and bank, while
   negative handles compare in full. Reject an earlier alias, not merely an
   exact duplicate, before deriving the UI slot from that original selector. */
static int same_party_handle(uint32_t a,uint32_t b){
    if((a^b)&0x80000000u)return 0;
    return b&0x80000000u?a==b:!((a^b)&0x7ffffu);
}
static int once(uint64_t actor,uint32_t handle,XcxNativeActionWeaponSample *s,const char **why){
    uint8_t type,ready;uint32_t self,children[16];uint64_t vtable,owner,object,control,model,next;
    unsigned char kind_header[24],party[0x54];uint16_t slot_field;
    memset(s,0,sizeof *s);s->actor=actor;s->handle=handle;
    if(!pointer(actor) || resolve(handle)!=actor || !rd(actor+0xb4,&type,1) || type!=2 ||
       !rd(actor+0x130,&self,4) || self!=handle || !rd(actor+0x1e0,&s->kind,8) || !pointer(s->kind) ||
       !rd(s->kind,kind_header,sizeof kind_header) || u64(kind_header)!=MAIN(0x1c300f8) ||
       u32(kind_header+8)!=handle || u64(kind_header+16)!=actor ||
       !rd(s->kind+0x139c,&s->weapon_mode,4) || s->weapon_mode>1)
        return held(why,"weapon player generation/kind");
    for(unsigned i=0;i<2;i++){
        XcxNativeActionWeaponEntry *w=&s->weapons[i];
        if(!rd(actor+0x180+4*i,&w->handle,4) || !(w->actor=resolve(w->handle)) ||
           w->actor==actor || (i && (w->handle==s->weapons[0].handle || w->actor==s->weapons[0].actor)) ||
           !rd(w->actor,&vtable,8) || vtable!=MAIN(0x1c33200) ||
           !rd(w->actor+0xb4,&type,1) || type!=7 ||
           !rd(w->actor+0x130,&self,4) || self!=w->handle ||
           !rd(w->actor+0x134,&w->parent,4) || w->parent!=handle)
            return held(why,"weapon current type7/self/parent");
        if(!rd(w->actor+0x1c8,&object,8) || object || !rd(w->actor+0x1d0,&control,8) || control ||
           !rd(w->actor+0x220,&model,8) || model)
            return held(why,"weapon native holder/model callback");
        if(!rd(w->actor+0x180,children,sizeof children))return held(why,"weapon child handle read");
        for(unsigned j=0;j<16;j++)if(children[j])return held(why,"weapon child handles");
        if(!rd(w->actor+0x148,&w->attachment,8) || !pointer(w->attachment) ||
           !rd(w->attachment,&next,8) || next!=w->attachment)
            return held(why,"weapon attachment sentinel");
        /* Toggle does not dispatch through this kind for type7, but retaining
           the exact backlink also makes the snapshot usable by Arts guards. */
        if(!rd(w->actor+0x1e0,&w->kind,8) || !pointer(w->kind) ||
           !rd(w->kind+8,&self,4) || self!=w->handle ||
           !rd(w->kind+16,&owner,8) || owner!=w->actor)
            return held(why,"weapon kind owner");
    }
    if(!rd(MAIN(0x1df5950),&ready,1) || !(ready&1) || !rd(MAIN(0x1df58d0),party,sizeof party) ||
       !rd(actor+0x28e,&slot_field,2) || slot_field>3)
        return held(why,"weapon party initialized/slot");
    unsigned matches=0;
    for(unsigned i=0;i<4;i++)for(unsigned j=0;j<2;j++){
        uint32_t candidate=u32(party+0xc+20*i+4*j);
        if(same_party_handle(handle,candidate)){
            if(j || i!=slot_field || candidate!=handle)return held(why,"weapon party selector alias");
            matches++;s->party_slot=i;
        }
    }
    if(matches!=1)return held(why,"weapon exact foot party member");
    if(!rd(MAIN(0x1f90530),&s->ui_root,8))return held(why,"weapon party UI root read");
    /* Original34d0c0 returns null for an absent UI root, so original1aacf0
       naturally omits the byte write. A present record must own its context. */
    if(s->ui_root){
        if(!pointer(s->ui_root) || !rd(s->ui_root,&vtable,8) || vtable!=MAIN(0x1c494b8))
            return held(why,"weapon party UI root type");
        s->ui_record=s->ui_root+0x28+(uint64_t)s->party_slot*0xb0;
        if(!rd(s->ui_record,&vtable,8) || vtable!=MAIN(0x1c49248) ||
           !rd(s->ui_record+8,&s->ui_context,8) || !pointer(s->ui_context) ||
           !plat_mem_readable(s->ui_context,0x345))return held(why,"weapon party UI context");
    }
    if(resolve(handle)!=actor || resolve(s->weapons[0].handle)!=s->weapons[0].actor ||
       resolve(s->weapons[1].handle)!=s->weapons[1].actor)return held(why,"weapon generation changed");
    return 1;
}
int xcx_native_action_weapon_sample(uint64_t actor,uint32_t handle,XcxNativeActionWeaponSample *out,const char **why){
    XcxNativeActionWeaponSample first,second;
    if(why)*why="weapon snapshot unavailable";
    if(!out)return 0;
    memset(out,0,sizeof *out);
    if(!once(actor,handle,&first,why) || !once(actor,handle,&second,why))return 0;
    if(memcmp(&first,&second,sizeof first))return held(why,"weapon owned snapshot changed");
    *out=first;if(why)*why=NULL;return 1;
}
