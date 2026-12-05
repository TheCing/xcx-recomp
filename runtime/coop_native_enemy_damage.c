#include "coop_native_enemy_damage.h"
#include <stdatomic.h>
static atomic_flag lock=ATOMIC_FLAG_INIT;
static XcxNativeCombatAuthority authority;
static void *authority_context;
int xcx_native_enemy_damage_set_authority(XcxNativeCombatAuthority fn,void *context){
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    authority=fn;authority_context=fn?context:0;
    atomic_flag_clear_explicit(&lock,memory_order_release);return 1;
}
int xcx_native_enemy_damage_admit(const XcxNativeCombatContext *context,const void *bytes,size_t size){
    XcxNativeCombatFrame frame;
    if(!context||context->sender_peer!=1||context->retained_queue>1||!context->child||!context->child_control||
       (context->phase==XCX_NATIVE_COMBAT_SEND?context->local_peer!=1:
        (context->phase!=XCX_NATIVE_COMBAT_RECEIVE&&context->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH)||
        context->local_peer!=2||context->retained_queue)||
       !xcx_native_combat_frame_decode(bytes,size,&frame)||(frame.source_id>>48)!=1||(frame.target_id>>48)!=2)return 0;
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int accepted=authority?authority(authority_context,context,&frame,bytes,size):0;
    atomic_flag_clear_explicit(&lock,memory_order_release);return accepted==1;
}
