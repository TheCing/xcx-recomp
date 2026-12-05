/* V266: pure parts of the battle start redelivery (coop_native_enemy_receive.c
   battle_start_one). No native access. */
#ifndef XCX_COOP_NATIVE_BATTLE_START_H
#define XCX_COOP_NATIVE_BATTLE_START_H
#include <stdint.h>
#include <string.h>
#include <stddef.h>
enum { XCX_BATTLE_START_WAIT=0, XCX_BATTLE_START_POST=1, XCX_BATTLE_START_DROP=2 };
/* V286. Until V285 a remembered record that found no copy within 10 s was
   forgotten (a time of ours). The original has no time here: BattleStart
   (0x3c7830) is a script function, a quest starts its enemy's battle once
   and that battle ends with the enemy; there is no script function that
   ends it. User's V285 session: the host skipped its scene and its story
   boss published its battle start at once; the guest watched its own scene
   and its copy was ready 11.6 s later, so the copy never got the battle
   flag: no attack was shown, no reward granted and no "enemy defeated"
   broadcast made on the guest. A record is now kept until its enemy's death
   is seen (or until 16 newer records of enemies never mirrored here have
   taken its place), and is looked at once per copy: 1 when this copy has not
   been answered yet (a copy made again after a world reset is a new one). */
static inline int xcx_native_battle_start_due(uint32_t answered_handle,uint32_t copy_handle){
    return copy_handle && answered_handle!=copy_handle;
}
/* What to do with a remembered battle start once its copy is ready: nothing
   to post when the original already set the battle flag or the copy is dead;
   wait while the copy's motion part is not ready (the original handler would
   only arm its deferred rule then); else post. */
static inline int xcx_native_battle_start_verdict(unsigned battle_flag,int32_t hp,int motion_ready){
    if(battle_flag || hp<=0)return XCX_BATTLE_START_DROP;
    return motion_ready?XCX_BATTLE_START_POST:XCX_BATTLE_START_WAIT;
}
/* The event block the original receiver builds from an actor event record
   (0x441414..0x441430): u32 event, u16 movement at +4, u64 parameter at +8, u32 0 at +0x10. */
static inline void xcx_native_battle_start_event(unsigned char out[0x18],uint16_t movement,uint64_t parameter){
    uint32_t event=0x14;memset(out,0,0x18);
    memcpy(out,&event,4);memcpy(out+4,&movement,2);memcpy(out+8,&parameter,8);
}
/* The battle start records (0x20302, event 0x14) of host enemies (id namespace 1)
   in one reliable action message; calls found(id, movement, parameter) for each. Returns their number. */
static inline unsigned xcx_native_battle_start_scan(const void *bytes,size_t size,void (*found)(uint64_t,uint16_t,uint64_t)){
    const unsigned char *p=bytes;size_t off=24;unsigned n=0;
    if(!bytes || size<32)return 0;
    while(off+16<=size){
        uint32_t h;memcpy(&h,p+off,4);size_t len=((h>>8)&255u)*8u+8u;
        if((h&0xff0000u)!=0x20000u || len<16 || len>size-off)break;
        if(h==0x20302 && len>=32){
            uint64_t actor,parameter;uint16_t event,movement;
            memcpy(&actor,p+off+8,8);memcpy(&event,p+off+16,2);memcpy(&movement,p+off+18,2);memcpy(&parameter,p+off+24,8);
            if(event==0x14 && (actor>>48)==1){n++;if(found)found(actor,movement,parameter);}
        }
        off+=len;
    }
    return n;
}
#endif
