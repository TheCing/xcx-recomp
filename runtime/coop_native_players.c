#include "coop_native_admission.h"
#include "coop_native_players.h"
#include "coop_native_player_binding.h"
#include "coop_native_skell.h"
#include "coop_native_companions.h"
#include "coop_native_presence.h"
#include "coop_native_player_flow.h"
#include "coop_native_enemy_damage_receive_observe.h"
#include "coop_area_gate.h"
#include "coop_local_backend.h"
#include "coop_native_property_queue_observe.h"
#include "coop_native_player_property_snapshot.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
static struct {
    unsigned enabled,publish,publishing,attempted,closing,retired,fault,role;
    unsigned reset_pending,rebinds;uint32_t candidate_handle;uint64_t candidate_ms;
    uint64_t controller,interface,interface_control,session,manager,owner,tls,thread,master,object,control,id,last_log,positive_ms;
    uint64_t actor_ms,pause_ms,pause_start_ms; /* V109 pause-safe world: last own actor update, last verified paused tick */
    int pause_reported;
    unsigned riding_logged;   /* V214 */
    unsigned interior,away;uint16_t present_state;   /* V284, coop_native_presence.h */
    uint32_t master_handle;
    unsigned char *scratch;
    XcxCoopAreaSnapshot area;
    XcxNativePlayerBindingState binding;
} players;
static atomic_flag lock=ATOMIC_FLAG_INIT;
static struct {
    unsigned enabled,depth,visits,emitted,held,follow,interesting,dirty_mask;
    uint64_t count,serial;
} property_observe;
static struct {
    unsigned enabled,depth,logged,held,last_mask;
    uint64_t record,record_control,insertions;
} property_tombstones;
int xcx_native_players_post_read(Cpu *c) {return xcx_native_player_flow_post_read(c);}
int xcx_native_players_resource_probe(Cpu *c) {return xcx_native_player_flow_resource_probe(c);}
static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t v=0;if(p>=0x10000 && !(p&7) && p<RT_ADDRESS_LIMIT-0x10000)(void)rd(p+off,&v,8);return v;
}
static uint32_t word(uint64_t p,unsigned off) {uint32_t v=0;(void)rd(p+off,&v,4);return v;}
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t g=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    if(h&0x80000000u)p+=0x1a028;
    if(!rd(p+0x20,&g,4) || g!=(h&0x7ffffu) || !rd(p+0x10,&actor,8))return 0;
    return actor;
}
static int master(uint64_t *actor,uint32_t *handle,XcxCoopAreaSnapshot *area) {
    unsigned char a[0x54],b[0x54];uint32_t h,flags;uint8_t type,cleanup;uint16_t slot;
    /* V212 (V211 manual: boarding a Skell read as a world reset and the
       session never recovered): party entry +0xa (byte 0x16 for slot 0)
       selects the active actor, 0 = the Skell (+0x10), nonzero = the
       character (+0xc), 0x174d14. The character stays the master while
       riding (handle, holder and object unchanged; only a visibility flag
       bit changes). */
    if(!rd(MAIN(0x1df58d0),a,sizeof a) || a[0x15]!=1 || a[0x16]>1)return 0;
    memcpy(&h,a+0xc,4);uint64_t p=resolve(h);
    if(!p || !rd(p+0xb4,&type,1) || type!=2 || word(p,0x130)!=h ||
       !rd(p+0x28e,&slot,2) || slot || !rd(p+0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))) ||
       !rd(p+0xd6,&cleanup,1) || (cleanup&6) ||
       !xcx_coop_observe_area(MOD_MAIN_BASE,rd,area) ||
       !rd(MAIN(0x1df58d0),b,sizeof b) || memcmp(a,b,sizeof a))return 0;
    *actor=p;*handle=h;return 1;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t x8) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(x8)c->x[8]=x8;
    uint64_t result=rt_call(c,fn,(int)n,a,b);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static int owner(Cpu *c) {
    return c==kern_cpu() && c->thread && players.owner==plat_thread_id() && players.tls==c->tpidr &&
        players.thread==(uint64_t)(uintptr_t)c->thread && field(players.controller,0x18)==players.session &&
        field(players.session,0x78)==players.manager && field(players.controller,0x10f0)==players.interface &&
        field(players.controller,0x10f8)==players.interface_control && field(players.interface,0)==MAIN(0x1c55fe8);
}
static struct { unsigned active,samples; uint64_t start,last; } reset_probe;
static float local_peak;static int local_peak_valid;
/* When this machine last noticed its own world reset begin (relaxed world follow). */
static uint64_t reset_seen_ms;
int xcx_native_players_local_hp(int32_t *hp) {
    /* Read only: the local player's current HP from its native battle class. */
    if(!hp || !players.enabled || !players.attempted || players.retired || !players.master)return 0;
    uint64_t battle=field(players.master,0x200);
    return battle && field(battle,0x10)==players.master && rd(battle+0x250,hp,4);
}
void xcx_native_players_world_state(unsigned *rebinds,int *resetting,uint64_t *reset_ms) {
    if(rebinds)*rebinds=players.rebinds;
    if(resetting)*resetting=players.reset_pending!=0;
    if(reset_ms)*reset_ms=reset_seen_ms;
}
/* Relaxed admission: a party wipe or an unrevived player's landmark respawn
   rebuilds the local world (new master generation, slot1 restored to the
   offline companion) while the native session and both registered network
   objects survive. Re-attach instead of quarantining. */
static int relaxed_world_rebind(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
static void fail(const char *why) {
    if(!players.fault)rt_log("native players: quarantined: %s; no retry",why);
    /* V77 diagnostic: a party wipe resets the world while the native session
       survives. Record what the reset does to the bound native objects. */
    if(!players.fault && !strcmp(why,"master, world or execution owner changed")){
        reset_probe.active=1;reset_probe.start=plat_now_ms();
    }
    players.fault=1;
}
/* The ordinary mission enables controller45fd50's whole typed-object update
   pass together with appearance events. This world experiment keeps that pass
   disabled and updates only its retained, attached local player through the
   original callback. Do not run this alongside the ordinary mission pass. */
static int publication_owner(Cpu *c) {
    uint64_t actor=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};
    uint8_t manager_updates=1,events=1,local=0,ready=0,enabled=0,gate=1;int8_t slot=-1;
    uint64_t component=players.binding.binding.component;
    uint64_t clock=field(MAIN(0x2782e08),0),strong=UINT64_MAX;
    uint64_t world_service=field(field(MAIN(0x1e0cc48),0),0x78);
    uint64_t record=field(players.object,0x38),record_control=field(players.object,0x40),record_strong=UINT64_MAX;
    uint16_t type=0,registered_type=0;uint8_t removed=2;
    return owner(c) && field(world_service,0xcf0)==players.controller &&
        master(&actor,&h,&area) && actor==players.master && h==players.master_handle &&
        !memcmp(&area,&players.area,sizeof area) &&
        rd(players.controller+0x10e9,&manager_updates,1) && !manager_updates &&
        rd(players.interface+0x21,&events,1) && !events &&
        field(players.control,0)==MAIN(0x1c563a0) && rd(players.control+8,&strong,8) && strong<=0x100000 &&
        players.object==players.control+0x20 && field(players.object,0)==MAIN(0x1c55b88) &&
        field(players.object,8)==players.object && field(players.object,0x10)==players.control &&
        field(players.object,0x18)==players.manager+0x28 && field(players.object,0x20)==players.id &&
        field(players.object,0x28)==players.role && rd(players.object+0x30,&local,1) && local==1 &&
        rd(players.object+0x48,&ready,1) && ready==1 && rd(players.object+0x1d8,&slot,1) && !slot &&
        record && record_control && record==record_control+0x20 && field(record,0)==players.id &&
        rd(record_control+8,&record_strong,8) && record_strong<=0x100000 &&
        rd(record+8,&type,2) && type==3 && rd(MAIN(0x1d869d2),&registered_type,2) && registered_type==type &&
        rd(record+0xc,&removed,1) && !(removed&2) &&
        field(actor,0x1c8)==players.object && field(actor,0x1d0)==players.control &&
        component && field(actor,0x1d8)==component && field(component,0)==MAIN(0x1c33958) &&
        word(component,8)==h && field(component,0x10)==actor &&
        rd(component+0x60,&enabled,1) && enabled==1 && rd(component+0x20,&gate,1) && !gate &&
        field(MAIN(0x1c55b88),0x40)==MAIN(0x43e140) &&
        field(MAIN(0x1c55b88),0x58)==MAIN(0x3b00f0) &&
        clock && (word(clock,0x4c)&~1u)==2 && rt_dispatch_lookup(MAIN(0x43e140));
}
typedef struct PropertyObserveOwner {
    uint64_t object,control,record,record_control,child,child_control,count;
} PropertyObserveOwner;
static int property_observe_owner(Cpu *c,PropertyObserveOwner *s) {
    memset(s,0,sizeof *s);XcxLocalBackendStatus b={0};
    if(!owner(c) || players.closing || players.fault || players.binding.phase!=1 ||
       !players.publish || field(players.master,0x1c8)!=players.object ||
       field(players.master,0x1d0)!=players.control ||
       field(players.object,0)!=MAIN(0x1c55b88) || field(players.control,0)!=MAIN(0x1c563a0) ||
       field(players.object,8)!=players.object || field(players.object,0x10)!=players.control ||
       field(players.object,0x20)!=players.id ||
       !xcx_local_backend_status(&b) || b.faulted || b.retired)return 0;
    s->object=players.object;s->control=players.control;
    s->record=field(s->object,0x38);s->record_control=field(s->object,0x40);
    s->child=field(b.peer.object,0x40);s->child_control=field(b.peer.object,0x48);
    uint16_t type=0;uint64_t strong=0,weak=0;
    return s->record && s->record_control && s->record==s->record_control+0x20 &&
        field(s->record,0)==players.id && rd(s->record+8,&type,2) && type==3 &&
        s->child && s->child_control && s->child==s->child_control+0x20 &&
        field(s->child,0)==MAIN(0x1ca1e38) && field(s->child_control,0)==MAIN(0x1ca2000) &&
        rd(s->child_control+8,&strong,8) && strong<=0x100000 &&
        rd(s->child_control+16,&weak,8) && weak<=0x100000 &&
        rd(s->object+0x1a08,&s->count,8) && s->count<=63;
}
static unsigned property_status_keys(const XcxNativePropertyDirtySnapshot *s) {
    unsigned mask=0;
    for(unsigned i=0;i<s->count;i++)
        mask|=s->keys[i]==10?1u:s->keys[i]==266?2u:s->keys[i]==522?4u:0u;
    return mask;
}
static void property_keys_text(const XcxNativePropertyDirtySnapshot *s,char *out,size_t n) {
    size_t used=0;out[0]=0;
    for(unsigned i=0;i<s->count && used<n;i++) {
        int wrote=snprintf(out+used,n-used,"%s%u",i?",":"",s->keys[i]);
        if(wrote<0 || (size_t)wrote>=n-used)break;
        used+=(size_t)wrote;
    }
}
static int property_observe_site(Cpu *c,unsigned site) {
    static const uint64_t addresses[3]={MAIN(0xbb1f7c),MAIN(0xbb2020),MAIN(0xbb219c)};
    static const char *names[3]={"before","delta-after","full-after"};
    if(!property_observe.depth || !c || c!=kern_cpu() || !c->thread ||
       c->x[30]!=addresses[site] || property_observe.emitted>=96 ||
       (site && !property_observe.interesting))return 0;
    if(!site && ++property_observe.visits>4096)return 0;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    PropertyObserveOwner first,second;XcxNativePropertyQueueSnapshot s;
    const char *why="owned publisher/peer";
    if(!property_observe_owner(c,&first) || field(c->x[19],0)!=first.object ||
       field(c->x[19],8)!=first.control || (site && c->x[25]!=first.child) ||
       c->sp<0x10000 || (c->sp&15) || c->sp>RT_ADDRESS_LIMIT-0x100)goto unavailable;
    why="bounded coherent queue/dirty set";
    if(!xcx_native_property_queue_observe(first.child+0x20,players.id,c->sp+0x30,rd,&s))goto unavailable;
    why="publisher owner changed";
    if(!property_observe_owner(c,&second) || memcmp(&first,&second,sizeof first))goto unavailable;
    if(!site) {
        unsigned mask=property_status_keys(&s.input_dirty);
        if((property_observe.count!=UINT64_MAX && first.count!=property_observe.count) ||
           (mask && mask!=property_observe.dirty_mask))property_observe.follow=3;
        property_observe.count=first.count;property_observe.dirty_mask=mask;
        property_observe.interesting=property_observe.follow!=0;
        if(property_observe.follow)property_observe.follow--;
        property_observe.serial++;
        if(!property_observe.interesting)goto done;
    }
    char input[192],events[2304];property_keys_text(&s.input_dirty,input,sizeof input);
    size_t used=0;events[0]=0;
    for(unsigned i=0;i<s.matching_count;i++) {
        const XcxNativePropertyEventSnapshot *e=&s.events[i];char keys[192];
        property_keys_text(&e->dirty,keys,sizeof keys);
        int wrote=snprintf(events+used,sizeof events-used,
            "%s{%llx kind=%u flags=%u eligible=%u dirty=%u keys=[%s]}",i?",":"",
            (unsigned long long)e->address,e->kind,e->flags,e->eligibility_byte,e->dirty_present,keys);
        if(wrote<0 || (size_t)wrote>=sizeof events-used)break;
        used+=(size_t)wrote;
    }
    property_observe.emitted++;
    rt_log("native property queue observe: ms %llu role %u serial %llu site %s id %llx sdk-count %llu input-keys [%s] pending %u matching %u events [%s]; read-only, keys do not prove deletion",
        (unsigned long long)plat_now_ms(),players.role,(unsigned long long)property_observe.serial,names[site],
        (unsigned long long)players.id,(unsigned long long)first.count,input,s.pending_count,s.matching_count,events);
    goto done;
unavailable:
    /* Failure affects evidence only; never hold or override native publication. */
    if(property_observe.held<8 && (!property_observe.held || property_observe.interesting || (property_observe.count>0 && property_observe.count!=UINT64_MAX))) {
        property_observe.held++;
        rt_log("native property queue observe unavailable: role %u site %s reason %s; original continues",players.role,names[site],why);
    }
done:
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return 0;
}
typedef struct PropertyTombstoneSource {
    PropertyObserveOwner owner;
    XcxNativePlayerPropertySnapshot properties;
    uint64_t allocator,allocator_vtable,allocate,release;
    unsigned history;
    uint8_t marker;
    unsigned char rows[240];
} PropertyTombstoneSource;
static int property_tombstone_source(Cpu *c,PropertyTombstoneSource *s) {
    memset(s,0,sizeof *s);
    if(!publication_owner(c) || !property_observe_owner(c,&s->owner) || s->owner.count>3 ||
       field(c->x[19],0)!=s->owner.object || field(c->x[19],8)!=s->owner.control ||
       !xcx_native_player_flow_status_history(c,s->owner.object,s->owner.control,players.id,&s->history) ||
       (s->history&~7u) ||
       !rd(s->owner.object+0x650,&s->marker,1) || s->marker!=1 ||
       (s->owner.count && !rd(s->owner.object+0x658,s->rows,(size_t)s->owner.count*80)) ||
       !xcx_native_player_property_snapshot(s->owner.record,players.id,rd,&s->properties))return 0;
    for(unsigned i=0;i<3;i++) {
        const XcxNativePlayerStatusProperty *p=&s->properties.status[i];
        if(i<s->owner.count) {
            if(p->length!=80 || memcmp(p->row,s->rows+80*i,80))return 0;
        }else if(p->length>0 || (!p->length && !(s->history&(1u<<i))))return 0;
    }
    /* Original bb1610 retains this same allocator in the manager, record
       control and both property-tree allocators. Do not substitute a heap. */
    s->allocator=field(field(players.manager,8),0);
    if(!s->allocator || field(s->owner.record_control,0)!=MAIN(0x1ca1fc8) ||
       field(s->owner.record_control,0x18)!=s->allocator ||
       field(s->owner.record,0x10)!=s->allocator || field(s->owner.record,0x28)!=s->allocator)return 0;
    s->allocator_vtable=field(s->allocator,0);
    s->allocate=field(s->allocator_vtable,0x10);s->release=field(s->allocator_vtable,0x18);
    if(s->allocator_vtable!=MAIN(0x1c52068) || s->allocate!=MAIN(0x3b72cc) || s->release!=MAIN(0x3b7304) ||
       !rt_dispatch_lookup(s->allocate) || !rt_dispatch_lookup(s->release) ||
       !rt_dispatch_lookup(MAIN(0xbbcd90)) ||
       word(MAIN(0xbbcd90),0)!=0xd101c3ff || word(MAIN(0xbbcd90),4)!=0xa9027bfd ||
       word(MAIN(0xbbcd90),8)!=0xa90367fa || word(MAIN(0xbbcd90),12)!=0xa9045ff8 ||
       word(MAIN(0xbbd054),0)!=0xd65f03c0)return 0;
    return !property_tombstones.record ||
        (property_tombstones.record==s->owner.record && property_tombstones.record_control==s->owner.record_control);
}
static void property_tombstone_insert(Cpu *c,uint64_t record,unsigned key) {
    Cpu saved=*c;unsigned char old[16];
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    memcpy(old,players.scratch+0x40,sizeof old);
    uint64_t span[2]={(uint64_t)(uintptr_t)(players.scratch+0x50),(uint64_t)(uintptr_t)(players.scratch+0x50)};
    memcpy(players.scratch+0x40,span,sizeof span);
    /* bbcd90 has no normalized success return. The postcondition confirms
       completion; a failure quarantines future publication. The current native
       function still continues. The original allocator owns the inserted node. */
    (void)rt_call(c,MAIN(0xbbcd90),3,record+0x10,(uint64_t)key,(uint64_t)(uintptr_t)(players.scratch+0x40));
    memcpy(players.scratch+0x40,old,sizeof old);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
}
static void property_tombstone_before(Cpu *c) {
    if(!property_tombstones.depth || !c || c!=kern_cpu() || !c->thread ||
       c->x[30]!=MAIN(0xbb1f7c) || !players.scratch)return;
    const char *mode=cfg_get("XCX_NATIVE_COMBAT"),*custom=cfg_get("XCX_COOP_MODE");
    if(!mode || strcmp(mode,"living") || !custom || strcmp(custom,"off"))return;
    PropertyTombstoneSource first,second;
    if(!property_tombstone_source(c,&first) || !property_tombstone_source(c,&second) ||
       memcmp(&first,&second,sizeof first))goto held;
    property_tombstones.record=first.owner.record;property_tombstones.record_control=first.owner.record_control;
    unsigned missing=first.history&~(first.properties.live_mask|first.properties.empty_mask);
    for(unsigned i=0;i<3;i++)if(missing&(1u<<i)) {
        /* Recheck the same owner and SDK count before each original call. */
        if(!property_tombstone_source(c,&second) || memcmp(&first,&second,sizeof first))goto held;
        property_tombstone_insert(c,first.owner.record,10+256*i);
        PropertyTombstoneSource after;
        if(!property_tombstone_source(c,&after) ||
           memcmp(&first.owner,&after.owner,sizeof first.owner) || first.history!=after.history ||
           first.marker!=after.marker || memcmp(first.rows,after.rows,sizeof first.rows) ||
           first.allocator!=after.allocator || first.allocator_vtable!=after.allocator_vtable ||
           first.allocate!=after.allocate || first.release!=after.release ||
           after.properties.node_count!=first.properties.node_count+1 ||
           after.properties.empty_mask!=(first.properties.empty_mask|(1u<<i)) ||
           after.properties.live_mask!=first.properties.live_mask || after.properties.status[i].length) {
            {static unsigned notes;if(!xcx_native_passthrough_note(&notes,"players","status removal insertion postcondition"))fail("native status removal insertion postcondition");}return;
        }
        for(unsigned j=0;j<3;j++)if(j!=i && memcmp(&first.properties.status[j],&after.properties.status[j],sizeof after.properties.status[j])) {
            {static unsigned notes;if(!xcx_native_passthrough_note(&notes,"players","status removal altered another status property"))fail("native status removal altered another status property");}return;
        }
        first=after;property_tombstones.insertions++;
    }
    if(missing && missing!=property_tombstones.last_mask && property_tombstones.logged<24) {
        property_tombstones.logged++;
        rt_log("native status removals preserved: role %u id %llx count %llu keys-mask %u insertions %llu; original source setter, no receiver or queue rewrite",
            players.role,(unsigned long long)players.id,(unsigned long long)first.owner.count,missing,
            (unsigned long long)property_tombstones.insertions);
    }
    property_tombstones.last_mask=missing;return;
held:
    if(property_tombstones.held<4) {
        property_tombstones.held++;
        rt_log("native status removal preservation held: role %u; source ownership/history/coherence unavailable, original publication continues",players.role);
    }
}
int xcx_native_players_property_before(Cpu *c){
    /* Evidence observes the serialized tree before the optional repair. */
    (void)property_observe_site(c,0);property_tombstone_before(c);return 0;
}
int xcx_native_players_property_delta_after(Cpu *c){return property_observe_site(c,1);}
int xcx_native_players_property_full_after(Cpu *c){return property_observe_site(c,2);}

/* Relaxed (V109) pause-safe world. Opening the map or a menu pauses the
   local world update, so the own master's actor update (the liveness sample
   positive_ms) stops while the original native session and transport keep
   running (V106 host log). V108 manual: 250 ms into the host's map every
   player check failed ("player world/master lease"), the host held all
   inbound (150) and its own reliable actions, and after the map the original
   reliable-expiry writer bb05f0 faulted both peers. While no reset or close
   is pending and the same master handle still resolves to the same actor with
   the same settled area (master(): slot0, no inactive/cleanup flags, no area
   transition), the controller tick renews the sample itself. Publishing
   local properties still needs a real actor update. */
static void paused_world(Cpu *c) {
    uint64_t now=plat_now_ms();
    if(!relaxed_world_rebind() || players.closing || players.reset_pending || !players.object || !players.actor_ms ||
       players.binding.phase!=1 || !owner(c) || now<players.actor_ms || now-players.actor_ms<=250) {
        if(players.pause_reported && players.actor_ms && now>=players.actor_ms && now-players.actor_ms<=250) {
            rt_log("native players: world update resumed after %llu ms paused; master %08x unchanged",
                (unsigned long long)(players.actor_ms-players.pause_start_ms),players.master_handle);
            players.pause_reported=0;
        }
        players.pause_ms=0;return;
    }
    uint64_t a=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};
    /* A menu may change the controller flags or phase label of the area
       snapshot; the same map and scene without a transition is adopted, as
       the relaxed actor and flow paths already do for the same master. */
    int found=master(&a,&h,&area),same=found && a==players.master && h==players.master_handle;
    const char *why=!found?"master sample (party slot0, flags or area read)":!same?"master actor/handle changed":"area";
    if(same && memcmp(&area,&players.area,sizeof area)) {
        if(area.transition_active || area.scene_type!=players.area.scene_type ||
           memcmp(area.map_name,players.area.map_name,sizeof area.map_name)){same=0;why="area transition, map or scene changed";}
        else {
            static unsigned adopted;players.area=area;
            if(adopted<16){adopted++;
                rt_log("native players: paused world: area snapshot changed with the same master %08x, map and scene; adopted",h);}
        }
    }
    if(!same) {
        if(players.pause_reported!=2){players.pause_reported=2;
            rt_log("native players: own actor update stopped %llu ms ago and the %s check fails; liveness not renewed",
                (unsigned long long)(now-players.actor_ms),why);}
        players.pause_ms=0;return;
    }
    if(players.pause_reported!=1) {
        players.pause_reported=1;players.pause_start_ms=players.actor_ms;
        rt_log("native players: world update paused (no own actor update for %llu ms); master %08x and area unchanged; session processing continues",
            (unsigned long long)(now-players.actor_ms),h);
    }
    players.positive_ms=players.pause_ms=now;
}
/* Co-op gameplay is live: the own player object is bound to its master and
   no world reset or close is pending (relaxed admission only). */
int xcx_native_players_live(void) {
    return relaxed_world_rebind() && players.object && players.binding.phase==1 && !players.closing &&
        !players.reset_pending && !players.fault;
}
/* A stale enemy actor/master callback is current while the verified paused
   world froze it: it was fresh at the last real world frame. */
int xcx_native_players_paused_since(uint64_t when) {
    uint64_t now=plat_now_ms(),pause=players.pause_ms,actor=players.actor_ms;
    return relaxed_world_rebind() && pause && actor && when && now>=pause && now-pause<=250 &&
        when<=now && when+250>=actor;
}
void xcx_native_players_interior(int interior) {players.interior=interior!=0;}
int xcx_native_players_away(void) {return players.away!=0;}
static uint64_t call4(Cpu *c,uint64_t fn,uint64_t a,uint64_t b,uint64_t d,uint64_t e) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    uint64_t result=rt_call(c,fn,4,a,b,d,e);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
/* V284 (coop_native_presence.h): the own player object's and Skell object's
   state, set through the original setter under the same ownership checks as
   the publication. */
static void presence(Cpu *c,int ready) {
    if(!players.publish || players.closing || players.fault || players.reset_pending || players.binding.phase!=1 ||
       !players.object || !players.scratch)return;
    int step=xcx_native_presence_step((int)players.away,ready,(int)players.interior);
    if(step==XCX_NATIVE_PRESENCE_KEEP)return;
    uint16_t before=0,after=0;
    static unsigned waits;
    if(!publication_owner(c) || !rd(players.object+0x64,&before,2) ||
       field(field(players.interface,0),0x78)!=MAIN(0x447610) || !rt_dispatch_lookup(MAIN(0x447610))) {
        if(waits<4){waits++;
            rt_log("native players: presence: the own objects' state is not set yet (%s wanted): publication ownership or the original setter 0x447610 not available; tried again at the next tick",
                step==XCX_NATIVE_PRESENCE_LEAVE?"gone":"back");}
        return;
    }
    waits=0;
    if(step==XCX_NATIVE_PRESENCE_LEAVE)players.present_state=before;
    unsigned target=step==XCX_NATIVE_PRESENCE_LEAVE?XCX_NATIVE_PRESENCE_GONE_STATE:players.present_state;
    uint64_t pair=(uint64_t)(uintptr_t)(players.scratch+0x60);
    memcpy(players.scratch+0x60,&players.object,8);memcpy(players.scratch+0x68,&players.control,8);
    (void)call4(c,MAIN(0x447610),players.interface,3,pair,target);
    (void)rd(players.object+0x64,&after,2);
    players.away=step==XCX_NATIVE_PRESENCE_LEAVE;
    int skell=xcx_native_skell_presence(c,players.interface,pair,step==XCX_NATIVE_PRESENCE_LEAVE);
    rt_log("native players: presence: %s; own player object state %u -> %u by the original setter 0x447610 (interface +0x78), state block flags %x; own Skell object %s",
        step==XCX_NATIVE_PRESENCE_LEAVE?"this game has settled in the interior, the other game is told that its actors are gone":
                                         "gameplay is live again, the state from before is set again",
        (unsigned)before,(unsigned)after,word(players.object,0x78),skell?"set as well":"not registered, nothing set");
}
/* Gear changed during a session (friend's test 2026-12-21: a weapon changed
   on one game did not change on the other). The other game builds this
   player's character from the character block in the player's object. The
   game sends a new block through its own refresh 0x462c80: it builds the
   avatar's block (0xd5dc, then 0x34a700 into a buffer) and gives it to the
   setter 0x449710, which raises the object's block version (+0x560); the other
   game's post-read turns the new version into creation event 0x4a selector 4
   and builds the character again. The game calls that refresh through 0x4def50
   when a menu that changed gear closes, but before the new gear is in the
   avatar's data, so the block it sends still holds the old gear (host log
   20261221-214942: 35 bytes of the gear part differ right after it); on the
   guest it finds no object at all.

   Every 30 publications the block the game would build now is compared with
   the one built at the check before (the object's own copy is no reference:
   on the guest its first 0x40 bytes and a few more hold values the built block
   leaves at 0). When it differs at two checks in a row, the new block is given
   to the setter as the refresh does (gear_send). Publications run only while
   the world runs, so nothing is sent while the player is still in the menus.
   The refresh itself finds the object through the session's own player
   lookup, which finds nothing on the guest (block version 0 -> 0 there), so
   the setter is called with this game's object. */
static int gear_send(Cpu *c,unsigned char *block,uint8_t *before,uint8_t *after) {
    if(!players.scratch || field(field(players.interface,0),0xb0)!=MAIN(0x449710) || !rt_dispatch_lookup(MAIN(0x449710)))return 0;
    (void)rd(players.object+0x560,before,1);
    uint64_t pair=(uint64_t)(uintptr_t)(players.scratch+0x60);
    memcpy(players.scratch+0x60,&players.object,8);memcpy(players.scratch+0x68,&players.control,8);
    (void)call4(c,MAIN(0x449710),players.interface,3,pair,(uint64_t)(uintptr_t)block);
    (void)rd(players.object+0x560,after,1);
    return 1;
}
static void gear_refresh(Cpu *c) {
    static unsigned char *buffer,previous[0x348];static unsigned ticks,differs,known,refreshes,follow[2];static uint8_t sent_version;
    ++ticks;
    /* The other game's post-read 0x43ebbc raises the appearance revision in
       the read that brought the new block version, and posts the creation
       event for a revision only at its next read of the object
       (0x43ebd8..0x43ec28 come before 0x43ec50..0x43ec64). A player who
       stands still or rides a Skell publishes nothing more, and the event
       stayed owed (guest log 20261221-214537: "version 2, revision 2, posted
       for 1" until the end of the run). The state block is marked changed
       30 and 120 publications after the block was sent, as the original
       update marks it (0x43e18c: orr 2 into object +0x78): each mark is one
       more record of this object, and one more read on the other game. */
    for(unsigned k=0;k<2;k++)if(follow[k] && ticks==follow[k]) {
        follow[k]=0;
        *(volatile uint32_t *)(uintptr_t)(players.object+0x78)=word(players.object,0x78)|2u;
    }
    if(ticks%30)return;
    if(!rt_dispatch_lookup(MAIN(0xd5dc)) || !rt_dispatch_lookup(MAIN(0x34a700)))return;
    if(!buffer)buffer=mem_kernel_alloc(0x380,16);
    if(!buffer)return;
    memset(buffer,0,0x380);
    (void)call(c,MAIN(0xd5dc),1,(uint64_t)(uintptr_t)buffer,0,0);
    (void)call(c,MAIN(0x34a700),1,(uint64_t)(uintptr_t)buffer,0,0);
    /* The game's own refresh has run since the last check (the host's does
       when a menu that changed gear closes: block version 0 -> 1 in the logs
       of 20261221-213056 and -214212, before this check saw the change). The
       setter 0x43e708 copies the block's gear part to the object unchanged
       (0x279 bytes, block +0x78 -> object +0x290). When that part of the
       object is what the game would build now, the refresh has sent this
       gear and the check sends nothing: two versions a second apart are two
       builds of the character on the other game. When it is not (the refresh
       ran before the new gear was in the avatar's data), the comparison
       below sends the block as for any other change. */
    uint8_t version=0;unsigned char held[0x279];(void)rd(players.object+0x560,&version,1);
    if(known && version!=sent_version && rd(players.object+0x290,held,sizeof held)) {
        unsigned stale=0;for(unsigned k=0;k<sizeof held;k++)stale+=held[k]!=buffer[0x78+k];
        sent_version=version;
        if(refreshes<50)rt_log("native players: gear check: the game's own refresh set the player's character block (block version %u); %u byte(s) of its gear part differ from the block built now%s",
            (unsigned)version,stale,stale?"":"; nothing is sent by the check");
        if(!stale){differs=0;memcpy(previous,buffer,sizeof previous);return;}
    }
    sent_version=version;
    if(!known){known=1;memcpy(previous,buffer,sizeof previous);
        rt_log("native players: gear check: the player's character block is watched; a change is sent with the original setter 0x449710");return;}
    unsigned first=0,last=0,count=0;
    for(unsigned k=0;k<sizeof previous;k++)if(buffer[k]!=previous[k]){if(!count)first=k;last=k;count++;}
    if(!count){differs=0;return;}
    if(++differs<2)return;
    differs=0;
    uint8_t before=0,after=0;
    if(!gear_send(c,buffer,&before,&after))return;
    memcpy(previous,buffer,sizeof previous);sent_version=after;
    follow[0]=ticks+30;follow[1]=ticks+120;
    if(++refreshes<=50)
        rt_log("native players: gear check: the player's character block changed (%u bytes, +0x%x..0x%x); sent again by the original setter 0x449710, block version %u -> %u",
            count,first,last,(unsigned)before,(unsigned)after);
}
static int publish(Cpu *c) {
    if(players.fault)return 0;
    if(!players.publish || players.closing || players.binding.phase!=1)return 1;
    uint64_t now=plat_now_ms(),registration[2],again[2];uint8_t before=0,after=0;
    /* Local properties are published only from a running world (a paused
       world's state does not change); the session keeps running (V109). */
    if(!players.actor_ms || now<players.actor_ms || now-players.actor_ms>250)return 1;
    if(!publication_owner(c) || !rd(players.object+0x1a5c,&before,1) ||
       !rd(players.object+0x38,registration,sizeof registration)) {
        fail("native publication ownership or mission gate");return 0;
    }
    property_observe.depth=property_observe.enabled;
    property_tombstones.depth=property_tombstones.enabled;
    property_observe.interesting=0;
    (void)call(c,MAIN(0x43e140),1,players.object,0,0);
    property_observe.depth=0;
    property_tombstones.depth=0;
    if(!publication_owner(c) || !rd(players.object+0x1a5c,&after,1) || after!=(uint8_t)(before+1) ||
       !rd(players.object+0x38,again,sizeof again) || memcmp(registration,again,sizeof again)) {
        {static unsigned notes;if(publication_owner(c) && xcx_native_passthrough_note(&notes,"players","publication callback outcome"))return 1;}
        fail("native publication callback outcome");return 0;
    }
    {   /* V230 (V229 manual and its carrier lines: every player record sent
           in the whole session, on both games, was a full record of about
           1.1 KB, one per update; in an area with many shared enemies it no
           longer fits behind their records, and the host's carriers held no
           player or Skell record at all). The original update marks the
           state block changed whenever the last posted state (+0x1a50)
           differs from the state (+0x64) (0x43e17c..0x43e194) and then
           publishes. The last posted state is written only at the end of
           the part that posts the mission appearance events
           (0x43e358: str w21,[x19,#0x1a50]), and that part runs only while
           the interface's events byte is set (0x43e25c). Here the local
           update runs with that byte clear, because outside a mission those
           events have no use for the local player, so +0x1a50 never
           followed the state and the block was marked on every update. The
           adapter writes what that part would have recorded, after the
           update, when the byte was clear: no event is posted, and the
           record published by this update already left with the state. */
        /* After each world reset the value is cleared once instead, as the
           original does for an object that must be shown again
           (0x43e270: str wzr,[x19,#0x1a50]): the next update marks the block
           and publishes the whole record once more, for the other game's
           new copy. */
        uint8_t events=1;uint16_t state=0;uint32_t posted=0;
        static unsigned seen_rebinds;unsigned rebinds=0;xcx_native_players_world_state(&rebinds,NULL,NULL);
        if(rebinds!=seen_rebinds && rd(players.interface+0x21,&events,1) && !events) {
            seen_rebinds=rebinds;
            *(volatile uint32_t *)(uintptr_t)(players.object+0x1a50)=0;
            rt_log("native players: world rebind %u: last posted state of the local player object cleared once; its next update publishes the whole record",rebinds);
        } else if(rd(players.interface+0x21,&events,1) && !events && rd(players.object+0x64,&state,2) &&
           rd(players.object+0x1a50,&posted,4) && posted!=state) {
            *(volatile uint32_t *)(uintptr_t)(players.object+0x1a50)=state;
            static unsigned reports;
            if(reports<16){reports++;
                rt_log("native players: last posted state of the local player object follows its state (%u -> %u, object +0x1a50); the original writes it after posting the mission events (0x43e358), which do not run here",
                    posted,(unsigned)state);}
        }
    }
    if(!players.publishing) {
        players.publishing=1;rt_log("native players: original local publication update active; mission appearance events remain disabled");
    }
    gear_refresh(c);
    /* V209: the local player's Skell network object, which the original
       mission setup creates right after the type-3 object (coop_native_skell.h). */
    xcx_native_skell_publish(c,players.interface,players.role);
    /* V307: the host's AI companions (coop_native_companions.h). */
    xcx_native_companions_publish(c,players.interface,players.role);
    return 1;
}
void xcx_native_players_register(void) {
    const char *mode=cfg_get("XCX_NATIVE_PLAYERS");
    players.enabled=mode && (!strcmp(mode,"bind") || !strcmp(mode,"play"));
    players.publish=players.enabled && !strcmp(mode,"play");
    const char *observe=cfg_get("XCX_NATIVE_STATUS_QUEUE_OBSERVE");
    property_observe.enabled=players.publish && observe && !strcmp(observe,"1");
    property_observe.count=UINT64_MAX;
    const char *tombstones=cfg_get("XCX_NATIVE_STATUS_TOMBSTONES");
    property_tombstones.enabled=players.publish && tombstones && !strcmp(tombstones,"1");
    xcx_native_player_flow_register(players.enabled && !strcmp(mode,"play"));
    if(players.enabled)rt_log("native players: isolated native player experiment mode %s",mode);
}
static void hex_bytes(char *out,const unsigned char *p,size_t n){
    static const char d[]="0123456789abcdef";
    for(size_t i=0;i<n;i++){out[2*i]=d[p[i]>>4];out[2*i+1]=d[p[i]&15];}out[2*n]=0;
}
static void reset_probe_tick(uint64_t controller){
    uint64_t now=plat_now_ms();
    if(!reset_probe.active || reset_probe.samples>=90 || now-reset_probe.last<1000)return;
    reset_probe.last=now;reset_probe.samples++;
    unsigned char party[0x54]={0};char party_hex[2*0x54+1];
    int party_ok=rd(MAIN(0x1df58d0),party,sizeof party);hex_bytes(party_hex,party,sizeof party);
    uint32_t h0=0,h1=0;memcpy(&h0,party+0xc,4);memcpy(&h1,party+0x20,4);
    uint64_t a0=resolve(h0),a1=resolve(h1);uint32_t f0=a0?word(a0,0xd0):0,f1=a1?word(a1,0xd0):0;
    XcxCoopAreaSnapshot area={0};int area_ok=xcx_coop_observe_area(MOD_MAIN_BASE,rd,&area);
    uint64_t world=field(MAIN(0x1df5960),0);uint8_t world_flags=0;if(world)(void)rd(world+0x10,&world_flags,1);
    rt_log("native players: reset probe %u ms %llu party-ok %d party %s slot0 %08x actor %llx flags %08x holder %llx/%llx/%llx slot1 %08x actor %llx flags %08x holder %llx/%llx/%llx",
        reset_probe.samples,(unsigned long long)(now-reset_probe.start),party_ok,party_hex,h0,(unsigned long long)a0,f0,
        (unsigned long long)(a0?field(a0,0x1c8):0),(unsigned long long)(a0?field(a0,0x1d0):0),(unsigned long long)(a0?field(a0,0x1d8):0),
        h1,(unsigned long long)a1,f1,
        (unsigned long long)(a1?field(a1,0x1c8):0),(unsigned long long)(a1?field(a1,0x1d0):0),(unsigned long long)(a1?field(a1,0x1d8):0));
    rt_log("native players: reset probe %u world %llx flags %02x area-ok %d map %.32s phase %.64s transition %u controller %u object %llx vtable %llx control %llx id %llx role %llu session %llx/%llx old-master %llx/%08x",
        reset_probe.samples,(unsigned long long)world,world_flags,area_ok,area.map_name,area.phase_label,area.transition_active,
        area.controller_available,(unsigned long long)players.object,(unsigned long long)(players.object?field(players.object,0):0),
        (unsigned long long)(players.object?field(players.object,0x10):0),(unsigned long long)(players.object?field(players.object,0x20):0),
        (unsigned long long)(players.object?field(players.object,0x28):0),(unsigned long long)field(controller,0x18),
        (unsigned long long)players.session,(unsigned long long)players.master,players.master_handle);
}
int xcx_native_players_controller(Cpu *c,uint64_t controller,unsigned role,int ready,int closing) {
    if(!players.enabled || players.retired)return 1;
    if(atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return 0;
    int quiet=0;
    if(closing)players.closing=1;
    reset_probe_tick(controller);
    /* The close in a changed world. What this module does at a close belongs to the world the session ran
       in: the detach of the local object from the master's actor, the release of the teammate's party slot
       (coop_native_player_flow.c, coop_native_player_slot.c). After a world change that the module has not
       bound to (a fast travel just before the close, or one during it: reset_pending, or a quarantine by the
       world checks) those actors and that slot are gone, and nothing of it can or need be undone: the
       original session's own close (main+0x4dd2ec) takes its two player objects with it, and the rebuild
       after the session (coop_native_session.c after_session: party records from the party list, then the
       coordinate travel) makes the party. So the module then reports quiet at once and touches nothing; its
       two references stay. Before, it never reported quiet and the close ran into the 15 s watchdog
       (coop_native_session.c CLOSE_WATCHDOG_MS), which ends the same way later. */
    if(players.closing && players.attempted && !players.fault && players.reset_pending)fail("the world changed before the close");
    if(players.fault) {
        if(players.closing) {
            static int told;
            if(!told){told=1;rt_log("native players: close in a changed world or after a quarantine: nothing of the old world is undone, the player objects are left to the original session's close; quiet");}
            quiet=1;
        }
        goto done;
    }
    /* V135: the old master can be destroyed without a final update, so also
       notice a different settled master from the controller tick. */
    if(players.attempted && !players.reset_pending && !players.closing && relaxed_world_rebind() && owner(c)) {
        uint64_t a=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};
        if(word(MAIN(0x1df58d0),0xc)!=players.master_handle || (master(&a,&h,&area) && h!=players.master_handle)) {
            players.reset_pending=1;players.candidate_handle=0;
            if(!reset_probe.active){reset_probe.active=1;reset_probe.start=plat_now_ms();}
            reset_seen_ms=plat_now_ms();
            rt_log("native players: world reset detected from the controller; master %08x no longer current",players.master_handle);
        }
    }
    if(players.attempted && players.reset_pending) {
        if(!owner(c) || controller!=players.controller || role!=players.role){fail("controller owner changed");goto done;}
        uint64_t a=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};uint64_t now=plat_now_ms();
        if(players.closing || !master(&a,&h,&area) || h==players.master_handle || area.transition_active ||
           field(a,0x1c8) || field(a,0x1d0) || field(a,0x1d8)){players.candidate_handle=0;goto done;}
        if(players.candidate_handle!=h){players.candidate_handle=h;players.candidate_ms=now;goto done;}
        if(now-players.candidate_ms<500)goto done;
        rt_log("native players: world rebind %u: master %08x -> %08x actor %llx; local object %llx kept, binding reset",
            players.rebinds+1,players.master_handle,h,(unsigned long long)a,(unsigned long long)players.object);
        players.master=a;players.master_handle=h;players.area=area;
        memset(&players.binding,0,sizeof players.binding);
        players.positive_ms=players.actor_ms=players.pause_ms=0;players.reset_pending=0;players.candidate_handle=0;players.rebinds++;
        goto done;
    }
    if(players.attempted) {
        if(!owner(c) || controller!=players.controller || role!=players.role){fail("controller owner changed");goto done;}
        paused_world(c);
        /* V284: the state change of a player who is away leaves through the
           same publication update, for as long as a state block is still
           marked changed (the original sends a block when its interval has
           passed, 0x436d84); nothing else is published from the interior. */
        presence(c,ready);
        if((ready || (players.away && ((word(players.object,0x78)&2u) || xcx_native_skell_state_pending()))) && !publish(c))goto done;
        int remote_quiet=1;
        if(players.binding.phase==1 || players.binding.phase==2) {
            uint64_t now=plat_now_ms();remote_quiet=0;
            if(players.positive_ms && now>=players.positive_ms && now-players.positive_ms<=250){
                remote_quiet=xcx_native_player_flow_tick(c,controller,role,players.object,players.control,
                    players.master_handle,players.positive_ms,players.closing);
                if(!players.closing)rt_native_enemy_damage_observe_tick(c);
            }
        }
        if(players.closing && (!players.binding.attempted || players.binding.phase==2 ||
           (players.binding.phase==0 && !players.binding.created_component))) {
            if(!remote_quiet)goto done;
            if(!players.retired && players.object) {
                (void)call(c,MAIN(0x43e380),1,players.object,0,0);
                (void)call(c,MAIN(0xbae8b0),1,players.object,0,0);
                (void)call(c,SDK(0x5b7970),1,players.control,0,0);
                players.object=players.control=0;players.retired=1;
                rt_log("native players: local object unregistered; native lifetime queue retains normal ownership");
            }
            quiet=1;
        }
        goto done;
    }
    if(players.closing){quiet=1;goto done;}
    if(!ready)goto done;
    uint64_t actor=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};
    uint8_t active=1;
    uint64_t session=field(controller,0x18),manager=field(session,0x78),interface=field(controller,0x10f0);
    if(!master(&actor,&h,&area) || (role!=1 && role!=2) ||
       field(controller,0)!=MAIN(0x1c56bc0) || field(interface,0)!=MAIN(0x1c55fe8) ||
       !field(controller,0x10f8) || !rd(interface+0x21,&active,1) || active ||
       field(manager,0)!=MAIN(0x1ca1e68) || field(manager,0x38)!=role ||
       field(actor,0x1c8) || field(actor,0x1d0) || field(actor,0x1d8))goto done;
    players.attempted=1;players.owner=plat_thread_id();players.tls=c->tpidr;
    players.thread=(uint64_t)(uintptr_t)c->thread;players.controller=controller;
    players.interface=interface;players.interface_control=field(controller,0x10f8);
    players.session=session;players.manager=manager;players.role=role;
    players.master=actor;players.master_handle=h;players.area=area;
    players.scratch=mem_kernel_alloc(0x80,16);
    if(!players.scratch){fail("registration scratch allocation");goto done;}
    memset(players.scratch,0,0x80);
    /* Original mission descriptor's two initial scalar fields are zero. The
       observed master occupies character slot0. Do not request actor creation. */
    float xyz[3],sine,cosine;
    if(!rd(actor+0x50,xyz,sizeof xyz) || !rd(actor+0x30,&sine,4) || !rd(actor+0x38,&cosine,4) ||
       !isfinite(xyz[0]) || !isfinite(xyz[1]) || !isfinite(xyz[2]) || !isfinite(sine) || !isfinite(cosine)) {
        fail("registration transform");goto done;
    }
    memcpy(players.scratch+0x10,xyz,12);
    float angles[2]={atan2f(sine,cosine),0};memcpy(players.scratch+0x20,angles,8);
    players.scratch[0x34]=1;
    uint64_t output=(uint64_t)(uintptr_t)(players.scratch+0x60);
    (void)call(c,MAIN(0x446720),2,interface,(uint64_t)(uintptr_t)players.scratch,output);
    uint64_t object=field(output,0),control=field(output,8);
    if(!object || object!=control+0x20 || field(object,0)!=MAIN(0x1c55b88) ||
       field(object,8)!=object || field(object,0x10)!=control || field(object,0x18)!=manager+0x28 ||
       field(object,0x28)!=role || !owner(c)) {fail("native player registration result");goto done;}
    if(call(c,MAIN(0x1732d30),1,control,0,0)!=control){fail("native player strong pin");goto done;}
    players.object=object;players.control=control;players.id=field(object,0x20);
    (void)call(c,SDK(0x5b79f0),1,control,0,0);
    rt_log("native players: registered local type3 %llx object %llx control %llx master %x; awaiting own actor update",
        (unsigned long long)players.id,(unsigned long long)object,(unsigned long long)control,h);
done:
    atomic_flag_clear_explicit(&lock,memory_order_release);return quiet;
}
/* V214 (V213 trace: while the host rode its Skell, publish() ran about 1.7
   times a second instead of every frame - the hidden pilot (still the master,
   party selector 0) is updated at a reduced rate, and publish() needs an
   actor update within 250 ms - so neither the Skell's movement nor the
   player's state left until the player got out). While the local player
   rides (party entry 0 +0xa = 0, 0x174d14), the Skell named by party entry 0
   +4 is the actor the game drives every frame; its update keeps the same
   liveness stamp the master's update keeps. Same owner/master/area checks. */
void xcx_native_players_riding_tick(Cpu *c,uint64_t skell_actor) {
    if(!players.enabled || !players.attempted || players.retired || players.fault || players.closing ||
       players.reset_pending || !players.object || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return;
    uint64_t master_actor=0;uint32_t h=0,skell=0;uint8_t selector=1;XcxCoopAreaSnapshot area={0};
    if(owner(c) && rd(MAIN(0x1df58d0)+0x16,&selector,1) && !selector && rd(MAIN(0x1df58d0)+0x10,&skell,4) &&
       resolve(skell)==skell_actor && master(&master_actor,&h,&area) && master_actor==players.master &&
       h==players.master_handle && !memcmp(&area,&players.area,sizeof area)) {
        players.positive_ms=players.actor_ms=plat_now_ms();
        if(!players.riding_logged){players.riding_logged=1;
            rt_log("native players: riding the Skell %08x; its every-frame update keeps the publication liveness (pilot %08x stays the master)",skell,h);}
    }
    atomic_flag_clear_explicit(&lock,memory_order_release);
}
void xcx_native_players_actor(Cpu *c,uint64_t actor,float dt) {
    if(!players.enabled || !players.attempted || players.retired || players.fault || actor!=players.master ||
       !isfinite(dt) || dt<=0 || atomic_flag_test_and_set_explicit(&lock,memory_order_acquire))return;
    uint64_t master_actor=0;uint32_t h=0;XcxCoopAreaSnapshot area={0};
    if(players.reset_pending)goto done;
    if(relaxed_world_rebind() && owner(c) && !players.closing) {
        if(!master(&master_actor,&h,&area) || master_actor!=actor || h!=players.master_handle) {
            players.reset_pending=1;players.candidate_handle=0;
            if(!reset_probe.active){reset_probe.active=1;reset_probe.start=plat_now_ms();}
            reset_seen_ms=plat_now_ms();
            rt_log("native players: world reset detected; master %08x no longer current; awaiting new master",players.master_handle);
            goto done;
        }
        if(memcmp(&area,&players.area,sizeof area)) {
            players.area=area;rt_log("native players: area changed with the same master %08x; adopted",h);
        }
    }
    if(!owner(c) || !master(&master_actor,&h,&area) || master_actor!=actor || h!=players.master_handle ||
       memcmp(&area,&players.area,sizeof area)) {fail("master, world or execution owner changed");goto done;}
    if(!players.object)goto done;
    players.positive_ms=players.actor_ms=plat_now_ms();
    if(players.closing) {
        if(players.binding.phase==1) {
            int r=xcx_native_player_binding_detach(1,&players.binding,c,actor,rd,resolve);
            rt_log("native players: local detach result %d phase %u",r,players.binding.phase);
            if(r!=1)fail("native component detach");
        }
        goto done;
    }
    if(!players.binding.attempted) {
        /* V219 (V218 manual: after a fast travel both players arrived riding
           and this attach returned the guard result -3; the layer quarantined
           and neither game published again). A pilot is attached too: party
           byte 0x16 (slot 0's active-actor selector) is 0 while riding. A
           guard rejection made no write and no native call, so it is tried
           again on the next update of this actor instead of ending the
           session's publication; any other failure still quarantines. */
        uint8_t selector=1;(void)rd(MAIN(0x1df58d0)+0x16,&selector,1);
        XcxNativePlayerBinding b={.actor=actor,.component=field(actor,0x1d8),.object=players.object,
            .control=players.control,.native_id=players.id,.local_peer=players.role,.guest_tls=c->tpidr,
            .handle=h,.character_slot=0,.riding=!selector};
        int r=xcx_native_player_binding_attach(1,&players.binding,c,actor,&b,rd,resolve);
        static unsigned attach_refusals;
        if(r==XCX_NATIVE_PLAYER_BINDING_GUARD) {
            uint32_t flags=0;(void)rd(actor+0xd0,&flags,4);
            if(attach_refusals<8 || !(attach_refusals&255))
                rt_log("native players: local attach not yet possible (%s; actor flags %08x riding %u component %llx holder %llx/%llx); retried on the next update, attempt %u",
                    xcx_native_player_binding_guard(),flags,!selector,(unsigned long long)field(actor,0x1d8),
                    (unsigned long long)field(actor,0x1c8),(unsigned long long)field(actor,0x1d0),attach_refusals+1);
            attach_refusals++;
            memset(&players.binding,0,sizeof players.binding);
            goto done;
        }
        rt_log("native players: local attach result %d phase %u component %llx riding %u after %u refusal(s)",r,players.binding.phase,
            (unsigned long long)players.binding.binding.component,!selector,attach_refusals);
        attach_refusals=0;
        if(r!=1){fail("native component attach");goto done;}
    }
    uint64_t now=plat_now_ms();
    {   /* Diagnostic: highest actor height since the last pose line (a jump). */
        float y=0;if(rd(actor+0x54,&y,4) && (!local_peak_valid || y>local_peak)){local_peak=y;local_peak_valid=1;}
    }
    if(now-players.last_log>=2000) {
        players.last_log=now;float a[3]={0},b[3]={0};int32_t hp[2]={0,0};
        uint64_t battle=field(actor,0x200);if(battle)(void)rd(battle+0x250,hp,8);
        if(rd(actor+0x50,a,12) && rd(players.object+0xe8,b,12))
            rt_log("native players: local pose actor %.3f,%.3f,%.3f object %.3f,%.3f,%.3f holder %llx/%llx peak-y %.3f hp %d/%d",
                a[0],a[1],a[2],b[0],b[1],b[2],(unsigned long long)field(actor,0x1c8),(unsigned long long)field(actor,0x1d0),
                local_peak_valid?local_peak:a[1],hp[0],hp[1]);
        local_peak_valid=0;
        uint8_t manager_updates=255,events=255,update=255;
        (void)rd(players.controller+0x10e9,&manager_updates,1);
        (void)rd(players.interface+0x21,&events,1);(void)rd(players.object+0x1a5c,&update,1);
        rt_log("native players: publication state manager %u events %u update %u dirty %x timer %llx",
            manager_updates,events,update,word(players.object,0x100),(unsigned long long)field(players.object,0x108));
    }
done:atomic_flag_clear_explicit(&lock,memory_order_release);
}
