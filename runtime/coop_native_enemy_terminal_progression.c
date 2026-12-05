#include "coop_native_enemy_terminal_progression.h"
#include <string.h>

#define MAIN(x) (UINT64_C(0x7000000000)+UINT64_C(x))
#define LIMIT UINT64_C(0x8000000000)
static int held(const char **why,const char *reason){if(why)*why=reason;return 0;}
static int ptr(uint64_t p,size_t n){return p>=0x10000&&!(p&7)&&p<LIMIT&&n<=LIMIT-p;}
static int rd(XcxNativeEnemyTerminalRead r,uint64_t p,void *v,size_t n){
    return p>=0x10000&&p<LIMIT&&n<=LIMIT-p&&r(p,v,n);
}
static int got(XcxNativeEnemyTerminalRead r,uint64_t at,uint64_t target){
    uint64_t value;return rd(r,at,&value,8)&&value==target;
}
static int once(const XcxNativeEnemyTerminalBinding *binding,XcxNativeEnemyTerminalRead r,
                XcxNativeEnemyTerminalProgression *s,const char **why){
    uint64_t game_vt[3],combat_vt,controller;
    if(!xcx_native_enemy_terminal_binding_snapshot(binding,r,&s->binding))
        return held(why,"terminal progression current recipient binding");
    if(!got(r,MAIN(0x1d54eb0),MAIN(0x1dc1620))||
       !got(r,MAIN(0x1d54eb8),MAIN(0x1dc1498))||
       !rd(r,MAIN(0x1dc1620),&s->game_ready,1)||!(s->game_ready&1)||
       !rd(r,MAIN(0x1dc1498),game_vt,sizeof game_vt)||
       game_vt[0]!=MAIN(0x1c29128)||game_vt[1]!=MAIN(0x1c29160)||game_vt[2]!=MAIN(0x1c29190)||
       !rd(r,MAIN(0x1dc1498)+0x180,&s->game_mode,4))
        return held(why,"terminal progression initialized game");
    /* The gameplay world state and scene/controller root are different
       native singletons. Only the former supplies the progression flags. */
    if(!got(r,MAIN(0x1d550f0),MAIN(0x1df5960))||
       !rd(r,MAIN(0x1df5950),&s->world_ready,1)||!(s->world_ready&1)||
       !rd(r,MAIN(0x1df5960),&s->world,8)||!ptr(s->world,0x18)||
       !rd(r,s->world+0x11,&s->world_flags,1)||
       !rd(r,MAIN(0x1e0cc48),&s->scene_root,8)||!ptr(s->scene_root,0x80)||
       !rd(r,s->scene_root+0x78,&s->scene,8)||!ptr(s->scene,0xd00)||
       !rd(r,s->scene+0xcf0,&controller,8)||controller!=binding->controller||
       !rd(r,s->scene+0xcf8,&s->controller_control,8)||!ptr(s->controller_control,24))
        return held(why,"terminal progression current world controller");
    if(!got(r,MAIN(0x1d55678),MAIN(0x1e0cc38))||
       !rd(r,MAIN(0x1e0cc38),&s->combat,8)||!ptr(s->combat,0x2ec)||
       !rd(r,s->combat,&combat_vt,8)||combat_vt!=MAIN(0x1c257b8)||
       !rd(r,s->combat+0x2e8,&s->combat_state,4)||
       !rd(r,binding->actor+0xb6,&s->participation,2))
        return held(why,"terminal progression participation/combat service");
    /* Original 1a4204: the world/mode condition is evaluated first. The
       remote actor flag only skips ef690 before the participation test. */
    if((s->world_flags&0x20)&&s->game_mode!=1&&s->game_mode!=2)
        s->branch=XCX_TERMINAL_WORLD_MODE_SKIP;
    else if(!(s->participation&0x20))s->branch=XCX_TERMINAL_NO_PARTICIPATION;
    else if(!s->combat_state)s->branch=XCX_TERMINAL_NO_COMBAT;
    else s->branch=XCX_TERMINAL_PROGRESSION_REQUIRED;
    return 1;
}
int xcx_native_enemy_terminal_progression_sample(
    const XcxNativeEnemyTerminalBinding *binding,unsigned enabled,
    XcxNativeEnemyTerminalRead r,XcxNativeEnemyTerminalProgression *out,const char **why){
    if(out)memset(out,0,sizeof *out);
    if(why)*why=NULL;
    if(!binding||enabled!=1||!r||!out||binding->role!=2)
        return held(why,"terminal progression explicit recipient observation");
    XcxNativeEnemyTerminalProgression a={0},b={0};
    if(!once(binding,r,&a,why)||!once(binding,r,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"terminal progression changed during observation");
    XcxNativeEnemyTerminalBinding after={0};
    if(!xcx_native_enemy_terminal_binding_snapshot(binding,r,&after)||
       memcmp(&after,&a.binding,sizeof after))return held(why,"terminal progression recipient changed after globals");
    *out=a;return 1;
}
