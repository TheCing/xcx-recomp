#include "coop_native_session_roster.h"
#include "coop_native_action_bundle.h"
#include <stdatomic.h>
#include <string.h>

static uint32_t le32(const unsigned char *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t le64(const unsigned char *p){return le32(p)|(uint64_t)le32(p+4)<<32;}
static void put32(unsigned char *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(unsigned char)(v>>(8*i));}

static _Atomic uint64_t known_players[2];
void xcx_native_action_bundle_set_players(uint64_t local,uint64_t remote){
    atomic_store_explicit(&known_players[0],local,memory_order_relaxed);
    atomic_store_explicit(&known_players[1],remote,memory_order_relaxed);
}
/* 1 = a known player, 0 = another actor while the players are known, -1 = unknown. */
static int known_player(uint64_t actor){
    uint64_t a=atomic_load_explicit(&known_players[0],memory_order_relaxed),
             b=atomic_load_explicit(&known_players[1],memory_order_relaxed);
    if(!a&&!b)return -1;
    return actor&&(actor==a||actor==b);
}

int xcx_native_combat_counter_record_decode(const void *bytes,size_t size,XcxNativeCombatCounterEvent *out){
    if(out)memset(out,0,sizeof *out);
    if(!bytes||!out||size!=24)return 0;
    const unsigned char *p=bytes;
    uint32_t classification=le32(p+16),delta=le32(p+20),flags=classification&~15u;
    if(le32(p)!=0x20205||!le64(p+8)||
       !((delta==1&&!flags)||(delta==UINT32_MAX&&(flags==0x10||flags==0x20))))return 0;
    out->actor_id=le64(p+8);out->classification=classification;
    out->delta=delta==1?1:-1;out->size=24;return 1;
}

int xcx_native_action_bundle_decode(const void *bytes,size_t size,XcxNativeActionBundle *out){
    if(out)memset(out,0,sizeof *out);
    if(!bytes||!out||size<48||size>XCX_NATIVE_ACTION_BUNDLE_MAX)return 0;
    const unsigned char *p=bytes;
    if(le64(p)||le32(p+8)!=size-8)return 0;
    struct Projection {
        uint64_t actor;
        unsigned size,owner;
        unsigned char bytes[XCX_NATIVE_ACTION_BUNDLE_MAX];
    } groups[2]={{0}};
    XcxNativeActionBundle bundle={0};
    unsigned group_count=0;size_t offset=24;
    while(offset<size){
        if(bundle.count==XCX_NATIVE_ACTION_BUNDLE_RECORDS||size-offset<24)return 0;
        uint32_t header=le32(p+offset);
        if(header==0x20205){
            XcxNativeCombatCounterEvent event;
            if(!xcx_native_combat_counter_record_decode(p+offset,24,&event))return 0;
            event.offset=(unsigned)offset;bundle.counters.events[bundle.counters.count++]=event;
            bundle.records[bundle.count++]=(XcxNativeActionBundleRecord){(unsigned)offset,24,XCX_NATIVE_ACTION_BUNDLE_COUNTER};
            offset+=24;continue;
        }
        unsigned record=header==0x20203?24:header==0x20302?32:header==0x20513?48:0;
        if(!record||record>size-offset)return 0;
        uint64_t actor=le64(p+offset+8);
        if(!actor)return 0;
        unsigned group=0;
        while(group<group_count&&groups[group].actor!=actor)group++;
        if(group==group_count){
            if(group_count==2)return 0;
            groups[group].actor=actor;groups[group].size=24;
            memcpy(groups[group].bytes,p,24);group_count++;
        }
        struct Projection *view=&groups[group];
        if(record>sizeof view->bytes-view->size)return 0;
        memcpy(view->bytes+view->size,p+offset,record);view->size+=record;
        bundle.records[bundle.count++]=(XcxNativeActionBundleRecord){(unsigned)offset,record,group};
        offset+=record;
    }
    if(!bundle.count)return 0;
    for(unsigned i=0;i<group_count;i++){
        struct Projection *view=&groups[i];
        put32(view->bytes+8,view->size-8);
        XcxNativeActionFrame player;XcxNativeEnemyActionFrame enemy;
        int is_enemy=xcx_native_enemy_action_frame_decode(view->bytes,view->size,&enemy);
        int strict_player=xcx_native_action_frame_decode(view->bytes,view->size,&player);
        /* Relaxed framing never claims a group the enemy decoder recognizes. */
        int is_player=strict_player ||
            (!is_enemy && xcx_native_action_relaxed() && xcx_native_action_frame_decode_framed(view->bytes,view->size,&player));
        /* V200/V203: the open (passthrough) enemy decoder frames any
           single-actor group by structure, so it also accepts a player's
           group; only the strict player decoder (the player's own events)
           keeps its claim there. V202 manual: letting the relaxed player
           framing claim it too took the boss's engagement group [7a, 14] as a
           second player group, the whole batch failed to decode and the host
           refused it - the guest's copy never entered battle. */
        int enemy_shape=is_enemy;
        if(strict_player && is_enemy && xcx_native_enemy_action_open)is_enemy=0;
        /* V204 (V203 manual: the boss's [7a, 14] still never left the host):
           the host player's own group in that batch, [target, 70, 7b], is not
           one the strict player decoder knows, so the open enemy decoder
           claimed it and the batch held two enemy groups. With the players
           known, the actor decides. */
        int known=xcx_native_enemy_action_open?known_player(view->actor):-1;
        if(known==1 && (is_player||is_enemy)){
            is_player=strict_player||xcx_native_action_frame_decode_framed(view->bytes,view->size,&player);is_enemy=0;
        }else if(known==0 && enemy_shape){is_enemy=1;is_player=0;}
        if(is_player+is_enemy!=1)return 0;
        if(is_player){
            if(bundle.player_size)return 0;
            bundle.player_size=view->size;bundle.player=player;view->owner=XCX_NATIVE_ACTION_BUNDLE_PLAYER;
            memcpy(bundle.player_bytes,view->bytes,view->size);
        }else{
            if(bundle.enemy_size)return 0;
            bundle.enemy_size=view->size;bundle.enemy=enemy;view->owner=XCX_NATIVE_ACTION_BUNDLE_ENEMY;
            memcpy(bundle.enemy_bytes,view->bytes,view->size);
        }
    }
    for(unsigned i=0;i<bundle.count;i++)
        if(bundle.records[i].owner!=XCX_NATIVE_ACTION_BUNDLE_COUNTER)
            bundle.records[i].owner=groups[bundle.records[i].owner].owner;
    *out=bundle;return 1;
}

/* Experimental passthrough flag shared with the roster gate (declared in
   coop_native_session_roster.h; defined here, which every roster build links). */
int xcx_native_roster_passthrough;unsigned xcx_native_roster_passthrough_count;
void (*xcx_native_roster_frame_observer)(unsigned,unsigned,uint16_t,const void *,size_t);
static atomic_flag authority_lock=ATOMIC_FLAG_INIT;
static XcxNativeActionBundleAuthority authority;
static void *authority_context;
static unsigned authority_counters;

int xcx_native_action_bundle_set_authority(XcxNativeActionBundleAuthority fn,void *context){
    if(atomic_flag_test_and_set_explicit(&authority_lock,memory_order_acquire))return 0;
    authority=fn;authority_context=fn?context:NULL;authority_counters=0;
    atomic_flag_clear_explicit(&authority_lock,memory_order_release);return 1;
}
int xcx_native_action_bundle_set_counter_authority(XcxNativeActionBundleAuthority fn,void *context){
    if(atomic_flag_test_and_set_explicit(&authority_lock,memory_order_acquire))return 0;
    authority=fn;authority_context=fn?context:NULL;authority_counters=fn!=NULL;
    atomic_flag_clear_explicit(&authority_lock,memory_order_release);return 1;
}

int xcx_native_action_bundle_admit(const XcxNativeCombatContext *context,const void *bytes,size_t size){
    XcxNativeActionBundle bundle;
    if(!context||context->sender_peer!=1||context->retained_queue>1||!context->child||!context->child_control||
       (context->phase==XCX_NATIVE_COMBAT_SEND?context->local_peer!=1:
        (context->phase!=XCX_NATIVE_COMBAT_RECEIVE&&context->phase!=XCX_NATIVE_COMBAT_PRE_DISPATCH)||
        context->local_peer!=2||context->retained_queue)||
       !xcx_native_action_bundle_decode(bytes,size,&bundle)||(!bundle.enemy_size&&!bundle.counters.count))return 0;
    unsigned reservations=0;
    for(unsigned i=0;i<bundle.enemy.count;i++){
        const XcxNativeEnemyActionEvent *event=&bundle.enemy.events[i];
        if((event->actor_id>>48)!=1||
           (event->target_id&&(event->target_id>>48)!=1&&(event->target_id>>48)!=2))return 0;
        /* Passthrough (experimental): more than one AI reservation is the
           original receiver's call, not a framing or identity rule. */
        if(event->subtype==0x13&&++reservations>1&&!xcx_native_roster_passthrough)return 0;
    }
    for(unsigned i=0;i<bundle.player.count;i++)
        if((bundle.player.events[i].actor_id>>48)!=1||
           (bundle.player.events[i].subtype==3&&bundle.player.events[i].target_id&&
            (bundle.player.events[i].target_id>>48)!=1))return 0;
    if(atomic_flag_test_and_set_explicit(&authority_lock,memory_order_acquire))return 0;
    int accepted=authority&&(!bundle.counters.count||authority_counters)?authority(authority_context,context,&bundle,bytes,size):0;
    atomic_flag_clear_explicit(&authority_lock,memory_order_release);return accepted==1;
}
