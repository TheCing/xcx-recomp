#include "coop_native_enemy_status22.h"
#include "cfg.h"
#include "host.h"
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
#include <string.h>
static int authority_one(uint64_t id,uint64_t *host_id,uint64_t *guest_id,const char **why){
    if(host_id)*host_id=0;if(guest_id)*guest_id=0;
    if(why)*why="enemy status22 living mode/arguments";
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*custom=cfg_get("XCX_COOP_MODE"),*session=cfg_get("XCX_NATIVE_SESSION");
    if(!host_id || !guest_id || !mode || strcmp(mode,"living") || !custom || strcmp(custom,"off") || !session)return 0;
    XcxNativePlayerCombatBinding p={0},again={0};XcxNativeEnemyCombatBinding e={0},after={0};
    if(why)*why="enemy status22 current player ownership";
    if(!xcx_native_player_flow_combat_binding(kern_cpu(),&p) ||
       strcmp(session,p.role==1?"host":"guest"))return 0;
    if(why)*why="enemy status22 current enemy ownership";
    int (*binding)(Cpu *,XcxNativeEnemyCombatBinding *)=p.role==1?
        xcx_native_enemies_combat_binding:xcx_native_enemy_receive_combat_binding;
    if(!binding(kern_cpu(),&e) || e.id!=id || !xcx_native_enemy_status22_check(&p,&e,why))return 0;
    if(why)*why="enemy status22 owner changed";
    if(!xcx_native_player_flow_combat_binding(kern_cpu(),&again) || !binding(kern_cpu(),&after) ||
       memcmp(&p,&again,sizeof p) || memcmp(&e,&after,sizeof e))return 0;
    *host_id=p.role==1?p.local_id:p.remote_id;*guest_id=p.role==2?p.local_id:p.remote_id;
    if(why)*why="enemy status22 current owners/resources accepted";
    return 1;
}
/* Milestone 1 step 2: answer for the slot of the asked enemy id. */
int xcx_native_enemy_status22_authority(uint64_t id,uint64_t *host_id,uint64_t *guest_id,const char **why){
    unsigned previous=xcx_native_enemy_slot_select_id(id);
    int r=authority_one(id,host_id,guest_id,why);
    xcx_native_enemy_slot_select(previous);return r;
}
