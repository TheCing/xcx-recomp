/* The host's AI companions, shared with the other game: see coop_native_companions.h. */
#include "coop_native_companions.h"
#include "coop_native_admission.h"
#include "coop_native_player_binding.h"
#include "coop_native_player_slot.h"
#include "coop_native_party_slot.h"
#include "coop_native_presence.h"
#include "coop_native_player_flow.h"
#include "coop_native_player_packet.h"
#include "coop_native_skell.h"
#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define SDK(x) (MOD_SDK_BASE+UINT64_C(x))
#define PARTY MAIN(0x1df58d0)
#define PLAYER_VTABLE MAIN(0x1c55b88)
#define ACTOR_VTABLE MAIN(0x1c33200)
#define SKELL_VTABLE MAIN(0x1c553c8)

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static uint64_t field(uint64_t p,unsigned off) { uint64_t v=0;(void)rd(p+off,&v,8);return v; }
static uint32_t word(uint64_t p,unsigned off) { uint32_t v=0;(void)rd(p+off,&v,4);return v; }
static uint64_t resolve(uint32_t h) {
    uint8_t ready=0;uint32_t g=0;uint64_t actor=0;
    if(!(h&0x7ffffu) || !rd(MAIN(0x1df58c0),&ready,1) || !(ready&1))return 0;
    uint64_t p=MAIN(0x1dc1868)+(uint64_t)((h>>19)&0xfff)*0x18;
    /* V312 (user's V311 session: no Skell object was created for either
       companion): a handle with bit 31 names the second actor table, where
       the Skells are (coop_native_skell.c resolve). */
    if(h&0x80000000u)p+=0x1a028;
    if(!rd(p+0x20,&g,4) || g!=(h&0x7ffffu) || !rd(p+0x10,&actor,8))return 0;
    return actor;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,uint64_t f,uint64_t x8) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if(x8)c->x[8]=x8;
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e,f);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static int enabled(void) {
    static int known=-1;
    if(known<0){const char *v=cfg_get("XCX_NATIVE_COMPANIONS");known=!(v && !strcmp(v,"off")) && xcx_native_passthrough();
        if(!known)rt_log("native companions: off (native_companions = off, or not a passthrough session)");}
    return known;
}
static unsigned char slot_mode(unsigned slot) {
    uint64_t characters=field(MAIN(0x1f90530),0);uint8_t mode=0;
    if(characters)(void)rd(characters+0x28+UINT64_C(0xb0)*slot+0x12,&mode,1);
    return mode;
}

/* ---------------------------------------------------------------- host -- */
typedef struct Owned {
    uint64_t object,control,id,interface;
    uint32_t handle;            /* the follower actor the object was made for */
    unsigned created,fault,logged_update,refusals;
    unsigned char *scratch;
    XcxNativePlayerBindingState binding;
    /* V311: the follower's Skell (party entry +4), published the same way
       through the original Skell class (coop_native_skell.c does it for the
       player's own Skell). */
    uint64_t skell_object,skell_control,skell_id;uint32_t skell_handle;
    unsigned skell_created,skell_fault,skell_refusals,skell_logged;
    unsigned skell_updates,skell_position_sends,skell_other_sends;uint64_t skell_diag_ms;   /* V313 diagnostic */
    unsigned char *skell_scratch;
    /* V365: what the object was last given: the start of the slot's character
       block (the name field) and of its Skell record. */
    unsigned char identity[0x348],skell_identity[0x40];unsigned identity_known,skell_identity_known;
    unsigned skell_gone;uint16_t skell_present_state;   /* V368: state 2 set on the Skell object while the slot has no Skell */
    XcxNativePlayerBindingState skell_binding;
    /* State 2 set on the object while its slot has no member (host_member_gone). */
    unsigned gone;uint16_t present_state;
    /* Updates of the object counted, and the two updates after a new block at
       which its state block is marked changed (object_update). */
    unsigned updates,follow[2];
} Owned;
static Owned owned[XCX_PARTY_SLOTS];
static unsigned host_role;
static atomic_flag host_lock=ATOMIC_FLAG_INIT;

static void host_fail(Owned *o,unsigned slot,const char *why) {
    if(!o->fault)rt_log("native companions: host: party slot %u: %s; this companion is not published in this session",slot,why);
    o->fault=1;
}
static void host_create(Cpu *c,Owned *o,unsigned slot,uint64_t interface,unsigned role,uint64_t actor,uint32_t handle) {
    float xyz[3],sine,cosine;uint16_t actor_slot=0;uint8_t type=0;
    if(field(actor,0)!=ACTOR_VTABLE || !rd(actor+0xb4,&type,1) || type!=2 || !rd(actor+0x28e,&actor_slot,2) || actor_slot!=slot ||
       field(actor,0x1c8) || field(actor,0x1d0) || field(actor,0x1d8))return;   /* not yet an idle follower actor: tried again */
    if(!rd(actor+0x50,xyz,sizeof xyz) || !rd(actor+0x30,&sine,4) || !rd(actor+0x38,&cosine,4) ||
       !isfinite(xyz[0]) || !isfinite(xyz[1]) || !isfinite(xyz[2]) || !isfinite(sine) || !isfinite(cosine))return;
    uint64_t characters=field(MAIN(0x1f90530),0);
    if(!characters || field(field(interface,0),0x218)!=MAIN(0x446720) || field(field(interface,0),0xb0)!=MAIN(0x449710) ||
       !rt_dispatch_lookup(MAIN(0x446720)) || !rt_dispatch_lookup(MAIN(0x449710)) || !rt_dispatch_lookup(MAIN(0x43e140))) {
        host_fail(o,slot,"the original creation, data setter or update is not callable here");return;
    }
    if(!o->scratch)o->scratch=mem_kernel_alloc(0x80,16);
    if(!o->scratch){host_fail(o,slot,"scratch allocation");return;}
    memset(o->scratch,0,0x80);
    /* The mission descriptor (0x16c000 +0xc0): +8 the party slot, +0x10 the
       position, +0x20 the angles, +0x34 = 1. */
    int32_t descriptor_slot=(int32_t)slot;memcpy(o->scratch+8,&descriptor_slot,4);
    memcpy(o->scratch+0x10,xyz,12);
    float angles[2]={atan2f(sine,cosine),0};memcpy(o->scratch+0x20,angles,8);
    o->scratch[0x34]=1;
    uint64_t output=(uint64_t)(uintptr_t)(o->scratch+0x60);
    o->created=1;   /* one creation call per follower actor, whatever comes of it */
    (void)call(c,MAIN(0x446720),2,interface,(uint64_t)(uintptr_t)o->scratch,0,0,0,output);
    uint64_t object=field(output,0),control=field(output,8);int8_t object_slot=-1;uint8_t mine=0;
    if(!object || object!=control+0x20 || field(object,0)!=PLAYER_VTABLE || field(object,8)!=object ||
       field(object,0x10)!=control || field(object,0x28)!=role || !rd(object+0x30,&mine,1) || mine!=1 ||
       !rd(object+0x1d8,&object_slot,1) || object_slot!=(int8_t)slot) {
        rt_log("native companions: host: party slot %u: creation result object %llx control %llx vtable %llx owner %llu local %u slot %d",
            slot,(unsigned long long)object,(unsigned long long)control,(unsigned long long)field(object,0),
            (unsigned long long)field(object,0x28),mine,(int)object_slot);
        host_fail(o,slot,"the original creation did not return a local player object for the slot");return;
    }
    if(call(c,MAIN(0x1732d30),1,control,0,0,0,0,0)!=control){host_fail(o,slot,"strong pin of the new object");return;}
    (void)call(c,SDK(0x5b79f0),1,control,0,0,0,0,0);
    /* The creation copied the avatar's character block (0x34a700). The
       follower's own block is the first 0x348 bytes of its slot's backing
       record; the original setter takes it as it takes the avatar's
       (0x462c80: interface +0xb0, type 3, the object's pair, the block). */
    uint64_t block=characters+0x510+UINT64_C(0x748)*slot;uint32_t name_before=word(object,0x258);
    memcpy(o->scratch+0x60,&object,8);memcpy(o->scratch+0x68,&control,8);
    /* V404 (the guest stopped on a skeleton file missing from its resource
       cache when a member was changed, 3 of about 18 runs; readouts V402 and
       V403, runs native-auto-v403-20261126-100247 and -100447). The block
       setter 0x43e708 raises the block's version (+0x560) unless the object's
       byte +0x56a, "no block set yet", is set, and clears that byte; the
       creation 0x446720 used it up for the avatar's block, so this second
       call, the follower's own first block, raised the version to 1. A
       receiver's post-read 0x43ebbc turns a version change into appearance
       revision 1 and, at the next read of the object, into creation event
       0x4a selector 4, "build this slot's character again" (0x461518):
       every companion copy was built a second time some seconds after it
       was created, and when a member change arrived before that owed event
       had been posted, the two events built the new member twice within
       0.7 s (fc181040_rig.skl constructed at ticks 5518 and 5560). The
       second build asked for its skeleton files while the first build's
       were being released, the lookup 0x333960 found none in the cache and
       made a resource without a skeleton from the read buffer, which the
       original then uses. The same was found and corrected for the
       companion's Skell object in V322 (+0x622). The byte is set for this
       one call, so the follower's first block is its object's first block,
       as an avatar's is: version 0, no revision, no second build. A later
       member change raises the version once and is built once. */
    uint8_t first_block=1,version_before=0,version_after=0;(void)rd(object+0x560,&version_before,1);
    *(volatile uint8_t *)(uintptr_t)(object+0x56a)=first_block;
    (void)call(c,MAIN(0x449710),4,interface,3,output,block,0,0);
    (void)rd(object+0x560,&version_after,1);
    rt_log("native companions: host: party slot %u: the follower's block is its object's first block (object +0x56a set for the original setter 0x43e708): block version %u -> %u",
        slot,(unsigned)version_before,(unsigned)version_after);
    /* V308 (user's V307 session: the guest built both companions with the
       avatar's data). The setter stages the block; the object's own update
       publishes it. It runs here once, before this session update sends the
       new object's first record, and at every session update from now on. */
    (void)call(c,MAIN(0x43e140),1,object,0,0,0,0,0);
    o->object=object;o->control=control;o->id=field(object,0x20);o->handle=handle;o->interface=interface;
    o->identity_known=rd(block,o->identity,sizeof o->identity)!=0;
    char name[32]={0};(void)rd(block,name,sizeof name-1);
    for(unsigned i=0;i<sizeof name-1 && name[i];i++)if(name[i]<32 || name[i]>126)name[i]='?';
    rt_log("native companions: host: party slot %u (%s, actor %08x, record mode %u): player object %llx id %llx created by the original 0x446720 for the slot; character block set by the original 0x449710 (name length %u -> %u); attach follows at the actor's own update",
        slot,name,handle,slot_mode(slot),(unsigned long long)object,(unsigned long long)o->id,name_before,word(object,0x258));
}
static void host_skell(Cpu *c,Owned *o,unsigned slot,uint64_t interface,unsigned role) {
    if(o->skell_fault)return;
    uint32_t handle=word(PARTY,0x10+0x14*slot);uint64_t actor=resolve(handle);
    /* V368 (user, V366 and V367 sessions: a member without a Skell was put in
       the slot of one that had one, and the first member's Skell stayed on
       the guest). The slot's Skell object is still published and nothing
       says its Skell is gone. The original's own word for that is the
       object's state (+0x64): the owner sets 2 through the online interface
       (0x447610(interface, 5, object pair, state); the original does it for
       its own Skell in 0x130340), and the receiver's object update then
       retires the actor the object holds (0x437c1c -> event 0x4a selector 2
       -> 0x4617ec -> 0x1ef7e0); state 1 builds it again. coop_native_skell.c
       does the same for the player's own Skell (V284, the Barracks). Here:
       2 while the slot's party entry names no Skell, the state it had
       before once it names one again. The object's update goes on running
       so that the state block is sent. */
    if(o->skell_object && !handle && o->skell_scratch && rt_dispatch_lookup(MAIN(0x447610))) {
        uint16_t before=0,after=0;
        if(field(o->skell_object,0)!=SKELL_VTABLE || field(o->skell_object,0x20)!=o->skell_id || !rd(o->skell_object+0x64,&before,2))return;
        if(!o->skell_gone) {
            uint64_t pair=(uint64_t)(uintptr_t)(o->skell_scratch+0x60);
            memcpy(o->skell_scratch+0x60,&o->skell_object,8);memcpy(o->skell_scratch+0x68,&o->skell_control,8);
            (void)call(c,MAIN(0x447610),4,interface,5,pair,2,0,0);
            (void)rd(o->skell_object+0x64,&after,2);
            o->skell_gone=1;o->skell_present_state=before;
            rt_log("native companions: host: party slot %u: the slot's member has no Skell; Skell object %llx state %u -> %u by the original setter 0x447610 (gone)",
                slot,(unsigned long long)o->skell_id,(unsigned)before,(unsigned)after);
        }
        (void)call(c,MAIN(0x437af0),1,o->skell_object,0,0,0,0,0);
        return;
    }
    if(!actor)return;
    if(!o->skell_created) {
        float xyz[3],sine,cosine;uint16_t actor_slot=0;uint8_t type=0;
        if(field(actor,0)!=ACTOR_VTABLE || !rd(actor+0xb4,&type,1) || type!=4 || !rd(actor+0x28e,&actor_slot,2) || actor_slot!=slot ||
           field(actor,0x1c8) || field(actor,0x1d0))return;
        if(!rd(actor+0x50,xyz,sizeof xyz) || !rd(actor+0x30,&sine,4) || !rd(actor+0x38,&cosine,4) ||
           !isfinite(xyz[0]) || !isfinite(xyz[1]) || !isfinite(xyz[2]) || !isfinite(sine) || !isfinite(cosine))return;
        uint64_t characters=field(MAIN(0x1f90530),0);
        if(!characters || field(field(interface,0),0x220)!=MAIN(0x446770) || !rt_dispatch_lookup(MAIN(0x446770)) ||
           !rt_dispatch_lookup(MAIN(0x437af0)) || !rt_dispatch_lookup(MAIN(0x4380b8)) || !rt_dispatch_lookup(MAIN(0x173ac4))) {
            o->skell_fault=1;rt_log("native companions: host: party slot %u: the original Skell creation, record setter or update is not callable here; its Skell is not published",slot);return;
        }
        if(!o->skell_scratch)o->skell_scratch=mem_kernel_alloc(0x80,16);
        if(!o->skell_scratch){o->skell_fault=1;return;}
        memset(o->skell_scratch,0,0x80);
        /* The mission descriptor of a Skell (0x443ae0): +8 the party slot,
           +0x10 position, +0x20 angles, +0x34 = 1, +0x35 the "may fly" bit
           from the original check 0x173ac4(slot). */
        int32_t descriptor_slot=(int32_t)slot;memcpy(o->skell_scratch+8,&descriptor_slot,4);
        memcpy(o->skell_scratch+0x10,xyz,12);
        float angles[2]={atan2f(sine,cosine),0};memcpy(o->skell_scratch+0x20,angles,8);
        o->skell_scratch[0x34]=1;
        unsigned may_fly=(unsigned)(call(c,MAIN(0x173ac4),1,slot,0,0,0,0,0)&1);
        o->skell_scratch[0x35]=(uint8_t)may_fly;
        uint64_t output=(uint64_t)(uintptr_t)(o->skell_scratch+0x60);
        o->skell_created=1;
        (void)call(c,MAIN(0x446770),2,interface,(uint64_t)(uintptr_t)o->skell_scratch,0,0,0,output);
        uint64_t object=field(output,0),control=field(output,8);int8_t object_slot=-1;uint8_t mine=0;
        if(!object || object!=control+0x20 || field(object,0)!=SKELL_VTABLE || field(object,8)!=object ||
           field(object,0x10)!=control || field(object,0x28)!=role || !rd(object+0x30,&mine,1) || mine!=1 ||
           !rd(object+0x1d8,&object_slot,1) || object_slot!=(int8_t)slot) {
            o->skell_fault=1;
            rt_log("native companions: host: party slot %u: the original Skell creation returned object %llx vtable %llx owner %llu local %u slot %d; its Skell is not published",
                slot,(unsigned long long)object,(unsigned long long)field(object,0),(unsigned long long)field(object,0x28),mine,(int)object_slot);
            return;
        }
        if(call(c,MAIN(0x1732d30),1,control,0,0,0,0,0)!=control){o->skell_fault=1;return;}
        (void)call(c,SDK(0x5b79f0),1,control,0,0,0,0,0);
        /* The creation copied the avatar's Skell record (0x34a830). The
           follower's own record is the 0x400 bytes behind its character
           block in the slot's backing; the original setter 0x4380b8 takes
           it as the creation and the owner's refresh 0x462d80 do. */
        uint64_t record=characters+0x510+UINT64_C(0x748)*slot+0x348;
        /* V322 (runs native-auto-v321-20261125-001112 and -001202: the guest
           stopped on a Skell weapon rig without a skeleton). The setter
           raises the object's appearance revision (+0x618) unless the
           object's "record not set yet" byte (+0x622) is set, which it then
           clears (0x4380c8..0x4380ec); the creation's own call, just above
           inside 0x446770, is that first set and leaves the revision alone.
           A second call here counted as a change of Skell, and the receiver's
           post-read (0x438580) turns a revision it has not seen into creation
           command 4, which built the companion's Skell at once: before its
           character was entered in the slot, so under the model set name of
           a slot without a member, and outside the order of
           coop_native_skell.c remote_update. The follower's record replaces
           the avatar's as the object's first record, so the byte is put back
           for this one call and the revision must come out unchanged. */
        uint8_t revision_before=0,revision_after=0,first=0;
        (void)rd(object+0x618,&revision_before,1);(void)rd(object+0x622,&first,1);
        *(volatile uint8_t *)(uintptr_t)(object+0x622)=1;
        (void)call(c,MAIN(0x4380b8),3,object,record,may_fly,0,0,0);
        (void)rd(object+0x618,&revision_after,1);
        rt_log("native companions: host: party slot %u: Skell object %llx takes the follower's record as its first record (object +0x622 was %u, set for the original setter's call); appearance revision %u -> %u",
            slot,(unsigned long long)object,first,revision_before,revision_after);
        (void)call(c,MAIN(0x437af0),1,object,0,0,0,0,0);
        o->skell_object=object;o->skell_control=control;o->skell_id=field(object,0x20);o->skell_handle=handle;
        o->skell_identity_known=rd(record,o->skell_identity,sizeof o->skell_identity)!=0;
        xcx_native_opaque_add(o->skell_id);
        rt_log("native companions: host: party slot %u: Skell object %llx id %llx created by the original 0x446770 for Skell actor %08x; may fly %u; its own record set by the original 0x4380b8; attach follows at the Skell's own update",
            slot,(unsigned long long)object,(unsigned long long)o->skell_id,handle,may_fly);
        return;
    }
    if(o->skell_object && handle!=o->skell_handle) {   /* V325: the Skell's new actor after a world reset, as for the follower */
        uint8_t type=0;uint16_t actor_slot=0;
        if(field(actor,0)!=ACTOR_VTABLE || !rd(actor+0xb4,&type,1) || type!=4 || !rd(actor+0x28e,&actor_slot,2) || actor_slot!=slot ||
           field(actor,0x1c8) || field(actor,0x1d0))return;
        rt_log("native companions: host: party slot %u: Skell actor %08x -> %08x (world reset); Skell object %llx kept, binding reset",
            slot,o->skell_handle,handle,(unsigned long long)o->skell_id);
        o->skell_handle=handle;memset(&o->skell_binding,0,sizeof o->skell_binding);o->skell_refusals=0;
    }
    if(!o->skell_object || handle!=o->skell_handle)return;
    if(o->skell_gone && o->skell_scratch) {   /* V368: the slot names a Skell again */
        uint16_t before=0,after=0;(void)rd(o->skell_object+0x64,&before,2);
        uint64_t pair=(uint64_t)(uintptr_t)(o->skell_scratch+0x60);
        memcpy(o->skell_scratch+0x60,&o->skell_object,8);memcpy(o->skell_scratch+0x68,&o->skell_control,8);
        (void)call(c,MAIN(0x447610),4,interface,5,pair,o->skell_present_state?o->skell_present_state:1,0,0);
        (void)rd(o->skell_object+0x64,&after,2);o->skell_gone=0;
        rt_log("native companions: host: party slot %u: the slot's member has a Skell again; Skell object %llx state %u -> %u by the original setter 0x447610 (back)",
            slot,(unsigned long long)o->skell_id,(unsigned)before,(unsigned)after);
    }
    {   /* V365: the slot's member was changed in Active Members: its Skell
           record is another Skell's. The original setter is called as the
           owner's refresh 0x462d80 calls it; it raises the appearance
           revision (+0x618), which the receiver's own post-read (0x438580)
           turns into its creation command 4. */
        uint64_t characters=field(MAIN(0x1f90530),0),record=characters?characters+0x510+UINT64_C(0x748)*slot+0x348:0;unsigned char now_id[sizeof o->skell_identity];
        if(record && o->skell_identity_known && rd(record,now_id,sizeof now_id) && memcmp(now_id,o->skell_identity,sizeof now_id)) {
            uint8_t revision_before=0,revision_after=0;(void)rd(o->skell_object+0x618,&revision_before,1);
            unsigned may_fly=(unsigned)(call(c,MAIN(0x173ac4),1,slot,0,0,0,0,0)&1);
            (void)call(c,MAIN(0x4380b8),3,o->skell_object,record,may_fly,0,0,0);
            (void)rd(o->skell_object+0x618,&revision_after,1);memcpy(o->skell_identity,now_id,sizeof now_id);
            rt_log("native companions: host: party slot %u: the slot's Skell record changed (another member); Skell object %llx given the new record by the original 0x4380b8, appearance revision %u -> %u",
                slot,(unsigned long long)o->skell_id,revision_before,revision_after);
        }
    }
    uint8_t before=0,after=0;
    if(field(o->skell_object,0)!=SKELL_VTABLE || field(o->skell_object,0x20)!=o->skell_id || !rd(o->skell_object+0x1bbc,&before,1)){o->skell_fault=1;return;}
    uint64_t position_timer=field(o->skell_object,0xf8+0x10),movement_timer=field(o->skell_object,0x1a0+0x10),state_timer=field(o->skell_object,0x70+0x10);
    (void)call(c,MAIN(0x437af0),1,o->skell_object,0,0,0,0,0);
    {   /* V313 diagnostic: what this Skell object published, every 2 s. */
        o->skell_updates++;
        if(field(o->skell_object,0xf8+0x10)!=position_timer || field(o->skell_object,0x1a0+0x10)!=movement_timer)o->skell_position_sends++;
        if(field(o->skell_object,0x70+0x10)!=state_timer)o->skell_other_sends++;
        uint64_t now=plat_now_ms();
        if(now-o->skell_diag_ms>=2000) {
            float pa[3]={0},po[3]={0};uint32_t d=0,fl=0;uint8_t sel=255;uint16_t st=0;
            (void)rd(actor+0x50,pa,12);(void)rd(actor+0xd0,&fl,4);(void)rd(o->skell_object+0xe8,po,12);(void)rd(o->skell_object+0x100,&d,4);
            (void)rd(PARTY+0x16+0x14*slot,&sel,1);(void)rd(o->skell_object+0x64,&st,2);
            rt_log("native companions: host: diag party slot %u Skell %08x sel %u flags %08x holder %llx component %llx actor %.1f,%.1f,%.1f object %.1f,%.1f,%.1f dirty %x state %u; in %u updates: position or movement published %u, state block %u",
                slot,handle,sel,fl,(unsigned long long)field(actor,0x1c8),(unsigned long long)field(actor,0x1d8),pa[0],pa[1],pa[2],po[0],po[1],po[2],d,(unsigned)st,
                o->skell_updates,o->skell_position_sends,o->skell_other_sends);
            {uint32_t w[30]={0};(void)rd(o->skell_object+0x128,w,sizeof w);   /* V320: as on the guest */
             rt_log("native companions: host: diag party slot %u values +0x128: %08x %08x %08x %08x %08x %08x %08x %08x | +0x148: %08x %08x %08x %08x %08x %08x | +0x160: %08x %08x %08x %08x %08x %08x %08x %08x | +0x180: %08x %08x %08x %08x %08x %08x %08x %08x",
                slot,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],w[8],w[9],w[10],w[11],w[12],w[13],w[14],w[15],w[16],w[17],w[18],w[19],w[20],w[21],w[22],w[23],w[24],w[25],w[26],w[27],w[28],w[29]);}
            o->skell_diag_ms=now;o->skell_updates=o->skell_position_sends=o->skell_other_sends=0;
        }
    }
    if(!rd(o->skell_object+0x1bbc,&after,1) || after!=(uint8_t)(before+1)){o->skell_fault=1;
        rt_log("native companions: host: party slot %u: the Skell object's update did not run; its Skell is no longer published",slot);return;}
    uint8_t events=1;uint16_t state=0;uint32_t posted=0;
    if(rd(interface+0x21,&events,1) && !events && rd(o->skell_object+0x64,&state,2) && rd(o->skell_object+0x1bb0,&posted,4) && posted!=state)
        *(volatile uint32_t *)(uintptr_t)(o->skell_object+0x1bb0)=state;
    if(!o->skell_logged){o->skell_logged=1;
        rt_log("native companions: host: party slot %u: the Skell object's own update 0x437af0 runs each session update",slot);}
}
/* V336, read-only (user's V335 session: the guest sees the host's followers
   run in place while they stand): for every party slot whose character holds
   a player object, the object's values +0x128..+0x1a8 (angles, movement,
   flags) beside the actor's own position, every 2 s on both games, so what
   the host publishes for a standing follower can be compared with what it
   publishes for its standing player and with what the guest holds. */
/* V374 EXPERIMENT (native_follower_input = zero; default: the original's
   values). A player object carries its character's movement input: an angle
   and a strength (object +0x18c, +0x190) and two flag bits (+0x194), set by
   0x43e670(object, angle, strength, flag, flag) from the interface setter
   0x449528, read on the other game on every update of the copy (0x1febb0:
   interface getter 0x44d6c0 -> 0x43e9ec, then 0x1f7004 and 0x1f8390).
   Readouts V371 to V373 (runs native-auto-v371-20261125-164316, -v373-
   20261125-165744): the guest's copy of a standing host follower goes into
   the run animation and stays in it exactly when the follower's object
   carried an input for two updates (61.85 at strength 0.47) while the
   follower did not change its place; a human's input always moves the
   character. With this setting the host gives the original setter no input
   for its followers' objects (angle 0, strength 0, flags clear); position,
   angles and every other block are untouched. Diagnostic until the
   automated animation measure and a walking run say what it does. */
int xcx_native_companions_follower_input(Cpu *c) {
    static int setting=-1;static unsigned zeroed;
    if(!c)return 0;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_INPUT");setting=v && !strcmp(v,"zero");
        if(setting)rt_log("native companions: the movement input of this game's followers is not put into their objects (native_follower_input = zero); experiment");}
    if(!setting || host_role!=1)return 0;
    uint64_t id=field(c->x[0],0x20);
    if(!id || !xcx_native_companions_is_follower_character(id))return 0;
    float angle,strength;memcpy(&angle,&c->v[0],4);memcpy(&strength,&c->v[1],4);
    if((angle!=0 || strength!=0 || (c->x[1]&1) || (c->x[2]&1)) && (zeroed<6 || !(zeroed%500))) {
        rt_log("native companions: host: follower object %llx: movement input angle %.2f strength %.2f flags %u %u not put into the object (%u so far)",
            (unsigned long long)id,(double)angle,(double)strength,(unsigned)(c->x[1]&1),(unsigned)(c->x[2]&1),zeroed+1);}
    if(angle!=0 || strength!=0 || (c->x[1]&1) || (c->x[2]&1))zeroed++;
    c->v[0]=0;c->v[1]=0;c->x[1]=0;c->x[2]=0;
    return 0;   /* the original setter runs with these values */
}
/* V362 (user directive 2026-11-25: Active Members for the host while the guest
   is connected). The main menu greys the entry when the byte +0x2641e of the
   game state is 0 (0x838e5c); 0x41dfa0 writes it each update as the AND of
   four original questions, and V361's readout showed the one that says no
   with a guest connected: 0xf17b8, which asks each party slot's character
   whose action part is busy for 0x1f8254(part), "is this member free" (four
   calls, returning to 0xf180c, 0xf1858, 0xf18a4, 0xf18f0 for slots 0 to 3).
   In our session one slot holds the other player's character (record mode 0x20), a
   copy whose state belongs to the other game: the host's game cannot wait
   for it to become free, and the original never asks this in a mission
   because the main menu's party entries do not exist there. For that slot's
   call, on the host, while the slot is a network member, the answer is "free";
   every other caller and every other slot gets the original's answer, and
   the three other questions are untouched. native_active_members = original
   in xcx.ini leaves the original's answer in place. */
int xcx_native_companions_member_free(Cpu *c) {
    if(!c)return 0;
    int slot=xcx_native_member_free_slot(c->x[30]-MOD_MAIN_BASE);   /* V364: any slot, the other player is in slot 2 in the automated story arrangement */
    if(slot<1)return 0;
    static int setting=-1;static unsigned answers;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_ACTIVE_MEMBERS");setting=!(v && !strcmp(v,"original"));}
    if(!enabled())return 0;
    uint64_t characters=field(MAIN(0x1f90530),0);uint8_t mode=0;
    int readable=characters && rd(characters+0x28+0xb0*(unsigned)slot+0x12,&mode,1);
    if(!xcx_native_member_free_answered(slot,host_role,setting,readable,mode))return 0;
    if(!answers)rt_log("native menu: Active Members: the host's \"is party slot %d's member free\" (0x1f8254 from 0xf17b8) is answered yes while the slot holds the other player's character (record mode 0x20); the other slots and the other three questions keep the original's answers",slot);
    answers++;c->x[0]=1;return 1;
}
/* V361, read-only (Active Members is greyed out for the host while a guest is
   connected). The main menu's entry function 0x838e24, asked "enabled?"
   (query 1, case 0x838e5c), answers from the byte +0x2641e of the game state
   *(*0x1d55158); when it is 0 the entry is greyed with message 0x2f. That
   byte is written on every update at 0x41dfa0..0x41dfe4 as the AND of four
   original questions: 0x112ef0() (every party slot), 0x416ae8(state+0x1d240)
   >= 1 (a count over save flags), 0xf17b8() (every member's character) and
   0x41e978() (every slot's second actor: its part +0x1f8 must hold an object
   at +0x20). This asks the same four questions again, as the original does
   each update, and prints the answers with each slot's data, to show which
   one says no while the guest is connected. Nothing is written. */
static void members_flag_diag(Cpu *c) {
    static unsigned count;   /* paced by movement_diag's sample, which calls this */
    if(count>=40)return;
    count++;
    uint64_t holder=field(MAIN(0x1d55158),0),state=holder?field(holder,0):0;uint8_t flag=0xff;
    if(!state || !rd(state+0x2641e,&flag,1))return;
    if(!rt_dispatch_lookup(MAIN(0x112ef0)) || !rt_dispatch_lookup(MAIN(0x416ae8)) || !rt_dispatch_lookup(MAIN(0xf17b8)) ||
       !rt_dispatch_lookup(MAIN(0x41e978)) || !rt_dispatch_lookup(MAIN(0x112ff0)))return;
    unsigned q1=(unsigned)call(c,MAIN(0x112ef0),0,0,0,0,0,0,0)&1u;
    int q2=(int)(uint32_t)call(c,MAIN(0x416ae8),1,state+0x1d240,0,0,0,0,0);
    unsigned q3=(unsigned)call(c,MAIN(0xf17b8),0,0,0,0,0,0,0)&1u;
    unsigned q4=(unsigned)call(c,MAIN(0x41e978),0,0,0,0,0,0,0)&1u;
    char text[1400];int n=0;text[0]=0;
    for(unsigned slot=0;slot<4;slot++) {
        uint32_t ch=word(PARTY,0xc+0x14*slot),sk=word(PARTY,0x10+0x14*slot);uint8_t b15=0,sel=0;
        (void)rd(PARTY+0x15+0x14*slot,&b15,1);(void)rd(PARTY+0xc+0x14*slot+0xa,&sel,1);
        uint64_t ca=resolve(ch),sa=resolve(sk),cp=ca?field(ca,0x1f8):0,sp=sa?field(sa,0x1f8):0;
        uint64_t co=cp?field(cp,0x20):0,so=sp?field(sp,0x20):0;uint8_t cb=0,sb=0;
        if(co)(void)rd(co+0x20,&cb,1);
        if(so)(void)rd(so+0x20,&sb,1);
        unsigned per=(unsigned)call(c,MAIN(0x112ff0),1,slot,0,0,0,0,0)&1u;
        /* V362: what 0xf17b8 asks of a busy member, 0x1f8254(part) = the object's method +0x58, and the object's class */
        int free_answer=co && cb && rt_dispatch_lookup(MAIN(0x1f8254))?(int)(call(c,MAIN(0x1f8254),1,cp,0,0,0,0,0)&1u):-1;
        uint64_t cls=co?field(co,0):0,method=cls?field(cls,0x58):0;uint8_t mode=0;
        {uint64_t characters=field(MAIN(0x1f90530),0);if(characters)(void)rd(characters+0x28+0xb0*slot+0x12,&mode,1);}
        n+=snprintf(text+n,sizeof text-(size_t)n,"; slot %u record mode %u: 0x1f8254 %d, object class main+%llx method main+%llx",slot,mode,free_answer,
            (unsigned long long)(cls>MOD_MAIN_BASE?cls-MOD_MAIN_BASE:cls),(unsigned long long)(method>MOD_MAIN_BASE?method-MOD_MAIN_BASE:method));
        if(n>=(int)sizeof text-1)break;
        n+=snprintf(text+n,sizeof text-(size_t)n,"; slot %u: character %08x actor %d part %d object %d busy %u, second %08x actor %d part %d object %d busy %u, byte+0x15 %u selector %u, 0x112ff0 %u",
            slot,ch,ca!=0,cp!=0,co!=0,cb,sk,sa!=0,sp!=0,so!=0,sb,b15,sel,per);
        if(n>=(int)sizeof text-1)break;
    }
    rt_log("native menu: Active Members availability byte %u; 0x112ef0 %u, 0x416ae8 %d, 0xf17b8 %u, 0x41e978 %u%s; read-only",flag,q1,q2,q3,q4,text);
}
/* V429, read-only (user's V428 session: "guest sees ai skells not animating
   attacks"): every change of the animation number of each party slot's Skell
   and of its rider, by the original's reader 0x1f81a0, on both games, so the
   sequence a follower's Skell plays in a fight on its owner's game can be laid
   beside the sequence its copy plays on the other game. */
static void skell_animation_changes(Cpu *c,const char *side) {
    static unsigned last_skell[XCX_PARTY_SLOTS],last_rider[XCX_PARTY_SLOTS],lines;
    if(lines>=6000 || !rt_dispatch_lookup(MAIN(0x1f81a0)))return;
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint8_t selector=255;(void)rd(PARTY+0xc+0x14*slot+0xa,&selector,1);
        uint64_t skell_actor=resolve(word(PARTY,0x10+0x14*slot)),actor=resolve(word(PARTY,0xc+0x14*slot));
        if(selector || !skell_actor || !actor)continue;
        uint64_t skell_part=field(skell_actor,0x1f8),part=field(actor,0x1f8);
        unsigned sa=skell_part?(unsigned)(call(c,MAIN(0x1f81a0),1,skell_part,0,0,0,0,0)&0xffff):0xffff;
        unsigned ra=part?(unsigned)(call(c,MAIN(0x1f81a0),1,part,0,0,0,0,0)&0xffff):0xffff;
        if(sa==last_skell[slot] && ra==last_rider[slot])continue;
        last_skell[slot]=sa;last_rider[slot]=ra;lines++;
        rt_log("native companions: %s: ridden Skell animation: ms %llu slot %u Skell %u rider %u",side,(unsigned long long)plat_now_ms(),slot,sa,ra);
    }
}
/* The request list of an action part's object (actor +0x1f8 -> +0x20; a character's is 0x2d20 bytes,
   made at 0x1f7818). It is a fixed list of 100 requests of 0x28 bytes: node k is at object
   +0xfa0 + 0x2c*k (node 0 is the list's head, its links are the bytes +0x28 to +0x2a of a node),
   the stack of free node numbers is the bytes at +0x20fc (entries 1 to 100), the number of free
   nodes the s32 at +0x2164 and the number of queued requests the u32 at +0x2168. The original's
   post 0x248b30 (the object's method +0x48, reached through 0x1f8278(part, request)) takes
   stack[free] and lowers free without a check; only the object's update empties the list
   (0x2219f0 -> 0x249250), and the part's update 0x1f6d8c leaves that update out while the world's
   time step is 0.

   The host's crash of 2026-12-13 and the changed animation arrays of the session after it: the
   host's world was paused (its own menu or map; 55 s and 118 s before the crash, 13 s before the
   change) while the session went on, and requests were still posted for its two AI followers, more
   than 100 of them. From the 101st on the post read its node number below the stack, out of the
   bytes of node 100's request: 0, then 0xff twice (the request's u16 at +0x24) and 0xdc four times
   (its unset parameter 0xdcdcdcdc at +0x20). Node 220 is object +0x3570 and node 255 is object
   +0x3b74, both past the end of the object and inside the next heap block, which for these
   followers was the animation player's array of motion record addresses (object +0x3010): entries
   174 to 179 and 366 to 371 became request bytes, entry 174 the request's kind 0xa and entry 176
   its unset parameter with the 3 beside it, 0x3dcdcdcdc, which the original's 0x3a714 then read as
   a motion record's address. The update after the pause puts the node numbers it frees back on the
   stack, 220 and 255 among them, so later requests are written into the array again.

   Which caller posts into the paused world is not known yet (the kind 0xa is posted by 0x1982dc,
   0x1a6d30 and 0x1aa9d4 of the actor's component); in the original a session's world is never
   paused. Entry hook of 0x248b30: a post that would take a node number
   outside 1 to 100 is left out, so the list stays at its 100 requests and nothing outside the
   object is written. The requests left out are of a paused world; the 100 kept are carried out by
   the first update after it, as the original does with what it queued. Also reported, for telling
   who posts into a paused world: the posts that find the list half full and more, with the
   request and the caller. */
static int request_slot(uint64_t object) {
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint64_t actor=resolve(word(PARTY,0xc+0x14*slot)),part=actor?field(actor,0x1f8):0;
        if(part && field(part,0x20)==object)return (int)slot;
    }
    return -1;
}
int xcx_native_companions_request_guard(Cpu *c) {
    static unsigned left_out,reported;
    if(!c)return 0;
    uint64_t object=c->x[0];int32_t free_nodes=0;uint32_t queued=0;uint8_t node=0;
    if(!rd(object+0x2164,&free_nodes,4) || !rd(object+0x2168,&queued,4))return 0;
    int room=free_nodes>=1 && free_nodes<=100 && rd(object+0x20fc+(uint64_t)free_nodes,&node,1) && node>=1 && node<=100;
    if(room && queued<50)return 0;
    if(room?(reported<120 && (queued==50 || queued==75 || queued==99)):(left_out<8 || !(left_out&1023))) {
        uint32_t r[10]={0};uint16_t motion=0;(void)rd(c->x[1],r,sizeof r);memcpy(&motion,(unsigned char *)r+0x24,2);
        if(room)reported++;
        rt_log("native companions: request list: ms %llu object %llx (party slot %d) holds %u requests, %d free: a request of kind %x (%08x %08x %08x %08x %08x %08x %08x %08x motion %x) from main+%llx is %s",
            (unsigned long long)plat_now_ms(),(unsigned long long)object,request_slot(object),queued,free_nodes,r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],motion,
            (unsigned long long)(c->x[30]-MOD_MAIN_BASE),room?"queued as the original does":"left out, the list is full (the original would write past the object)");
    }
    if(room)return 0;
    left_out++;
    return 1;
}
/* Read-only, every update, for every party slot: the request list's counts and its stack of free
   node numbers (see above). Reported once per object: a list more than half full, and a list
   whose counts or free node numbers are not the original's (a post has run past the 100 before,
   and the next ones write outside the object). */
static void request_list_watch(const char *side) {
    static struct { uint64_t object;uint32_t most;int bad; } kept[XCX_PARTY_SLOTS];
    static unsigned lines;
    if(lines>=200)return;
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle),part=actor?field(actor,0x1f8):0;
        uint64_t object=part?field(part,0x20):0;unsigned char q[0x70];
        if(!object || field(object,0)!=MAIN(0x1c34c18) || !rd(object+0x20fc,q,sizeof q)){kept[slot].object=0;continue;}
        if(kept[slot].object!=object){kept[slot].object=object;kept[slot].most=49;kept[slot].bad=0;}
        int32_t free_nodes;uint32_t queued;memcpy(&free_nodes,q+0x68,4);memcpy(&queued,q+0x6c,4);
        int bad=free_nodes<0 || free_nodes>100 || queued+(uint32_t)free_nodes!=100;unsigned wrong=0,at=0;
        for(int k=1;!bad && k<=free_nodes;k++)if(q[k]<1 || q[k]>100){if(!wrong)at=(unsigned)k;wrong++;}
        if((bad || wrong) && !kept[slot].bad) {
            kept[slot].bad=1;lines++;
            rt_log("native companions: %s: request list watch: ms %llu slot %u character %08x object %llx: %u requests, %d free, %u free node numbers outside 1 to 100 (the first at %u is %u): the list has been overrun",
                side,(unsigned long long)plat_now_ms(),slot,handle,(unsigned long long)object,queued,free_nodes,wrong,at,wrong?q[at]:0u);
        } else if(!bad && !wrong && queued>kept[slot].most) {
            kept[slot].most=queued+9;lines++;
            rt_log("native companions: %s: request list watch: ms %llu slot %u character %08x object %llx: %u requests queued, more than at the last report",
                side,(unsigned long long)plat_now_ms(),slot,handle,(unsigned long long)object,queued);
        }
    }
}
/* Read-only (see the request list above: the overrun list of a follower wrote into this array).
   The animation player is the action part's object's +0x18 (actor +0x1f8 -> +0x20 -> +0x18); its pack
   header is at +0x28 with the count of unnamed motions at +0x1c, and the array of their record
   addresses at +0x58 (0x37240 allocates it, 0x37cc0 fills it, 0x30520 builds the number tables from
   it). Every update, for every party slot: a copy of the array is kept, and a change of an entry
   under the same player, array and count is reported with what lies at the array's block now. */
static void animation_array_watch(const char *side) {
    enum { MAX=2048 };
    static struct { uint32_t handle,n;uint64_t player,array;uint64_t e[MAX];int known; } kept[XCX_PARTY_SLOTS];
    static unsigned lines;static uint64_t now_e[MAX];
    if(lines>=300)return;
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle),part=actor?field(actor,0x1f8):0;
        uint64_t action=part?field(part,0x20):0,player=action?field(action,0x18):0;
        uint64_t array=player?field(player,0x58):0,header=player?field(player,0x28):0;
        uint32_t n=header?word(header,0x1c):0;
        if(!array || !n){kept[slot].known=0;continue;}
        if(n>MAX)n=MAX;
        if(!rd(array,now_e,8ull*n)){
            if(kept[slot].known!=2){kept[slot].known=2;lines++;
                rt_log("native companions: %s: animation array watch: ms %llu slot %u character %08x player %llx array %llx count %u: the array cannot be read",
                    side,(unsigned long long)plat_now_ms(),slot,handle,(unsigned long long)player,(unsigned long long)array,n);}
            continue;
        }
        int same=kept[slot].known==1 && kept[slot].handle==handle && kept[slot].player==player && kept[slot].array==array && kept[slot].n==n;
        /* An unchanged array costs one read and one comparison; the entries are only followed below
           when the array is new or has changed. */
        if(same && !memcmp(now_e,kept[slot].e,8ull*n))continue;
        unsigned bad=0,first=n,changed=0;
        for(unsigned i=0;i<n;i++) {
            uint16_t head=0;
            if(!now_e[i] || (now_e[i]&3) || !rd(now_e[i],&head,2))bad++;
            if(same && now_e[i]!=kept[slot].e[i]){if(first==n)first=i;changed++;}
        }
        if(!same || changed) {
            uint64_t block=(array&~UINT64_C(0xfff))+0x10,block_word=0,array_word=0,action_word=0;
            (void)rd(block,&block_word,8);(void)rd(array,&array_word,8);(void)rd(action,&action_word,8);
            lines++;
            if(!same)
                rt_log("native companions: %s: animation array watch: ms %llu slot %u character %08x actor %llx action %llx player %llx header %llx array %llx count %u: first seen, %u entries that are no readable address",
                    side,(unsigned long long)plat_now_ms(),slot,handle,(unsigned long long)actor,(unsigned long long)action,(unsigned long long)player,
                    (unsigned long long)header,(unsigned long long)array,n,bad);
            else
                rt_log("native companions: %s: animation array watch: ms %llu slot %u character %08x action %llx player %llx array %llx count %u: %u entries CHANGED under the same player, first index %u was %llx is %llx; %u entries are no readable address now; the array's first word %llx, the word at its page +0x10 %llx",
                    side,(unsigned long long)plat_now_ms(),slot,handle,(unsigned long long)action,(unsigned long long)player,(unsigned long long)array,n,
                    changed,first,(unsigned long long)kept[slot].e[first],(unsigned long long)now_e[first],bad,
                    (unsigned long long)array_word,(unsigned long long)block_word);
        }
        kept[slot].known=1;kept[slot].handle=handle;kept[slot].player=player;kept[slot].array=array;kept[slot].n=n;
        memcpy(kept[slot].e,now_e,8ull*n);
    }
}
/* Read-only: the HP of each party slot's Skell (battle object actor +0x200,
   +0x250 current, +0x254 most), logged when it changes. */
static void skell_hp_watch(const char *side) {
    static int32_t last[XCX_PARTY_SLOTS][2];static uint32_t last_handle[XCX_PARTY_SLOTS];static unsigned lines;
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS && lines<200;slot++) {
        uint32_t handle=word(PARTY,0x10+0x14*slot);uint64_t actor=resolve(handle),battle=actor?field(actor,0x200):0;int32_t hp[2]={0,0};
        if(battle)(void)rd(battle+0x250,hp,8);
        if(handle==last_handle[slot] && !memcmp(hp,last[slot],sizeof hp))continue;
        last_handle[slot]=handle;memcpy(last[slot],hp,sizeof hp);lines++;
        rt_log("native companions: %s: Skell HP slot %u Skell %08x battle %llx hp %d/%d record mode %u",side,slot,handle,(unsigned long long)battle,hp[0],hp[1],slot_mode(slot));
    }
}
static void movement_diag(Cpu *c,const char *side) {
    static uint64_t last;static unsigned count;static float before[XCX_PARTY_SLOTS][3];
    uint64_t now=plat_now_ms();
    {   /* V402, read-only (the guest stops on a skeleton file that is not in the resource cache when a
           member was changed, and the changed member's copy lacks a stop animation): the character
           model manager's table of model sets (*(0x1f92e00): pointers at +0x10, count at +0x18; an
           entry's group index is the s16 at +0xb4 and the value 0xba1a0 stores is at +0xa8), and for
           every party slot's character its model (actor +0x1f0): flags +0x18, the word +0x208 and the
           loader +0x1ab8 that 0x1fb248 asks "loaded", with the loader's words +0x1a0, +0x224 and
           +0x228. One line whenever anything of it changes. */
        static unsigned char seen[0x400];static unsigned lines;unsigned char now_state[0x400];size_t used=0;
        memset(now_state,0,sizeof now_state);
        uint64_t manager=field(MAIN(0x1f92e00),0),table=manager?field(manager,0x10):0,count=manager?field(manager,0x18):0;
        char text[1500];size_t t=0;text[0]=0;
        for(uint64_t k=0;table && k<count && k<24 && used+24<=sizeof now_state;k++) {
            uint64_t e=field(table,(unsigned)(8*k));uint32_t value=0;int16_t group=-1;uint32_t w0=0,w1=0;
            if(e){(void)rd(e+0xa8,&value,4);(void)rd(e+0xb4,&group,2);(void)rd(e+0xb0,&w0,4);(void)rd(e+0xb8,&w1,4);}
            memcpy(now_state+used,&e,8);memcpy(now_state+used+8,&value,4);memcpy(now_state+used+12,&group,2);memcpy(now_state+used+14,&w0,4);memcpy(now_state+used+18,&w1,4);used+=24;
            if(e && t<sizeof text-80)t+=(size_t)snprintf(text+t,sizeof text-t," [%llu:%llx v%08x g%d %08x %08x]",(unsigned long long)k,(unsigned long long)e,value,(int)group,w0,w1);
        }
        for(unsigned slot=0;slot<XCX_PARTY_SLOTS && used+40<=sizeof now_state;slot++) {
            uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle),model=actor?field(actor,0x1f0):0,loader=model?field(model,0x1ab8):0;
            uint32_t v[6]={handle,model?word(model,0x18):0,model?word(model,0x208):0,loader?word(loader,0x1a0):0,loader?word(loader,0x224):0,actor?word(actor,0xd0):0};
            uint64_t parsed=loader?field(loader,0x228):0;
            memcpy(now_state+used,v,24);memcpy(now_state+used+24,&loader,8);memcpy(now_state+used+32,&parsed,8);used+=40;
            if(t<sizeof text-140)t+=(size_t)snprintf(text+t,sizeof text-t," | slot %u %08x flags %08x model flags %08x +208 %u loader %llx rec %u len %u parsed %llx",
                slot,handle,v[5],v[1],v[2],(unsigned long long)loader,v[3],v[4],(unsigned long long)parsed);
        }
        if(lines<400 && memcmp(seen,now_state,sizeof seen)){memcpy(seen,now_state,sizeof seen);lines++;
            rt_log("native companions: %s: model sets tick %llu count %llu:%s",side,(unsigned long long)frame_step_ticks(),(unsigned long long)count,text);}
    }
    {   /* V400, read-only (a copy of a member that was changed in plays the stop 198 or 199 its owner
           names and not 197): the animation numbers a character's animation player knows. The action
           part's object (+0x1f8 -> +0x20) holds the player at +0x18; its sorted table of (number, index)
           pairs is at +0x1c08 with the count at +0x1c40 (0x32f30, the original's lookup). Printed for
           every party slot whenever its character's handle or the count changes: the count and the
           numbers from 190 to 215. */
        static uint32_t seen_handle[XCX_PARTY_SLOTS],seen_count[XCX_PARTY_SLOTS];static unsigned tables;
        for(unsigned slot=0;slot<XCX_PARTY_SLOTS && tables<200;slot++) {
            uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle),part=actor?field(actor,0x1f8):0;
            uint64_t po=part?field(part,0x20):0,player=po?field(po,0x18):0;
            uint32_t n=player?word(player,0x1c40):0;uint64_t table=player?field(player,0x1c08):0;
            if(!player || (handle==seen_handle[slot] && n==seen_count[slot]))continue;
            seen_handle[slot]=handle;seen_count[slot]=n;tables++;
            char text[400];size_t used=0;text[0]=0;
            for(uint32_t k=0;table && k<n && k<4096 && used<sizeof text-12;k++) {
                uint32_t pair[2]={0,0};if(!rd(table+8ull*k,pair,8))break;
                if(pair[0]>=190 && pair[0]<=215)used+=(size_t)snprintf(text+used,sizeof text-used," %u",pair[0]);
            }
            /* V401: beside it, the name at the start of this game's own backing record of the slot
               (characters +0x510 +0x748*slot), the name in the player object the actor holds
               (+0x218), and the first words of the party record (characters +0x28 +0xb0*slot). */
            char own[20]={0},held[20]={0};uint32_t rec[6]={0};uint64_t characters=field(MAIN(0x1f90530),0),object=field(actor,0x1c8);
            if(characters){(void)rd(characters+0x510+UINT64_C(0x748)*slot,own,sizeof own-1);(void)rd(characters+0x28+UINT64_C(0xb0)*slot,rec,sizeof rec);}
            if(object)(void)rd(object+0x218,held,sizeof held-1);
            for(unsigned k=0;k<sizeof own-1;k++){if(own[k] && (own[k]<32 || own[k]>126))own[k]='?';if(held[k] && (held[k]<32 || held[k]>126))held[k]='?';}
            rt_log("native companions: %s: animation table slot %u character %08x: %u numbers; of 190 to 215:%s; backing record name [%s], object name [%s], party record %08x %08x %08x %08x %08x %08x",
                side,slot,handle,n,text,own,held,rec[0],rec[1],rec[2],rec[3],rec[4],rec[5]);
        }
    }
    if(now-last<2000 || count>=400)return;
    last=now;
    if(side[0]=='h')members_flag_diag(c);
    rt_log("native join roster: %s characters %08x %08x %08x %08x Skells %08x %08x %08x %08x",
        side,word(PARTY,0xc),word(PARTY,0x20),word(PARTY,0x34),word(PARTY,0x48),
        word(PARTY,0x10),word(PARTY,0x24),word(PARTY,0x38),word(PARTY,0x4c));
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle),object=actor?field(actor,0x1c8):0;
        if(!object || field(object,0)!=PLAYER_VTABLE)continue;
        uint32_t w[32]={0},flags=0;float p[3]={0};uint8_t mine=0;
        (void)rd(object+0x128,w,sizeof w);(void)rd(actor+0x50,p,12);(void)rd(actor+0xd0,&flags,4);(void)rd(object+0x30,&mine,1);
        float moved=sqrtf((p[0]-before[slot][0])*(p[0]-before[slot][0])+(p[2]-before[slot][2])*(p[2]-before[slot][2]));
        memcpy(before[slot],p,12);count++;
        {   /* V349, read-only: the first 0x260 bytes of the slot's player object, at the 6th and 12th sample
               of a slot, to compare the host's player with a follower and each with its copy on the guest. */
            static unsigned dumps[XCX_PARTY_SLOTS];dumps[slot]++;
            if(dumps[slot]==12 || dumps[slot]==30) {
                /* V371, read-only (a standing copy in the run animation on the
                   guest, another one beside it idle): the rest of the player
                   object, the actor's first 0x300 bytes, its action part
                   (+0x1f8) and that part's object (+0x20), in pieces of 0x200
                   bytes, to compare a good copy with a bad one in one run. */
                static const char digits[]="0123456789abcdef";unsigned char raw[0x200];char hex[2*0x200+1];
                uint64_t part=field(actor,0x1f8),part_object=part?field(part,0x20):0;
                struct {const char *what;uint64_t base;unsigned from,to;} areas[]={{"object",object,0x260,0x1c60},{"actor",actor,0,0x300},{"part",part,0,0x200},{"part object",part_object,0,0x400}};
                for(unsigned a=0;a<4;a++)for(unsigned off=areas[a].from;areas[a].base && off<areas[a].to;off+=sizeof raw) {
                    if(!rd(areas[a].base+off,raw,sizeof raw))break;
                    for(unsigned k=0;k<sizeof raw;k++){hex[2*k]=digits[raw[k]>>4];hex[2*k+1]=digits[raw[k]&15];}hex[2*sizeof raw]=0;
                    rt_log("native companions: %s: wide dump slot %u sample %u %s +0x%x: %s",side,slot,dumps[slot],areas[a].what,off,hex);
                }
            }
            if(dumps[slot]==6 || dumps[slot]==12) {
                unsigned char raw[0x260];static const char digits[]="0123456789abcdef";char hex[2*0x260+1];
                if(rd(object,raw,sizeof raw)) {
                    for(unsigned k=0;k<sizeof raw;k++){hex[2*k]=digits[raw[k]>>4];hex[2*k+1]=digits[raw[k]&15];}hex[2*sizeof raw]=0;
                    rt_log("native companions: %s: object dump slot %u id %llx local %u sample %u: %s",side,slot,(unsigned long long)field(object,0x20),mine,dumps[slot],hex);
                }
            }
        }
        {   /* V346, read-only: the animation number each party character and its Skell play now, by
               the original's own reader 0x1f81a0(actor part +0x1f8), the value the original puts
               into an actor record (0x1f06b0..0x1f06c4). A standing human reads 173. */
            uint32_t skell_handle=word(PARTY,0x10+0x14*slot);uint64_t skell_actor=resolve(skell_handle);
            uint64_t part=field(actor,0x1f8),skell_part=skell_actor?field(skell_actor,0x1f8):0;uint8_t selector=255;
            (void)rd(PARTY+0xc+0x14*slot+0xa,&selector,1);
            unsigned anim=part && rt_dispatch_lookup(MAIN(0x1f81a0))?(unsigned)(call(c,MAIN(0x1f81a0),1,part,0,0,0,0,0)&0xffff):0xffff;
            unsigned skell_anim=skell_part && rt_dispatch_lookup(MAIN(0x1f81a0))?(unsigned)(call(c,MAIN(0x1f81a0),1,skell_part,0,0,0,0,0)&0xffff):0xffff;
            /* V370, read-only (a copy that stands still in the run animation):
               where the actor is, where its object's position block says it is
               (+0xe8), and how far the nearest other party member's actor is. */
            float q[3]={0},nearest=-1;unsigned nearest_slot=9;(void)rd(object+0xe8,q,12);
            for(unsigned k=0;k<XCX_PARTY_SLOTS;k++) {
                float o2[3];uint64_t other=k!=slot?resolve(word(PARTY,0xc+0x14*k)):0;
                if(!other || !rd(other+0x50,o2,12))continue;
                float d=sqrtf((o2[0]-p[0])*(o2[0]-p[0])+(o2[1]-p[1])*(o2[1]-p[1])+(o2[2]-p[2])*(o2[2]-p[2]));
                if(nearest<0 || d<nearest){nearest=d;nearest_slot=k;}
            }
            rt_log("native companions: %s: animation now slot %u character %08x %u, Skell %08x %u, selector %u, moved %.2f m in 2 s; actor %.2f %.2f %.2f object %.2f %.2f %.2f apart %.2f m; nearest member slot %u at %.2f m",
                side,slot,handle,anim,skell_handle,skell_anim,selector,moved,p[0],p[1],p[2],q[0],q[1],q[2],
                sqrtf((q[0]-p[0])*(q[0]-p[0])+(q[1]-p[1])*(q[1]-p[1])+(q[2]-p[2])*(q[2]-p[2])),nearest_slot,nearest);
        }
        {   /* V338, read-only: the names of the character model's animation sets, five times per slot. */
            static unsigned named[XCX_PARTY_SLOTS];static uint32_t named_handle[XCX_PARTY_SLOTS];uint64_t model=field(actor,0x1f0);
            if(handle!=named_handle[slot]){named_handle[slot]=handle;named[slot]=0;}   /* V407: again for every new actor of the slot */
            if(model && named[slot]<3){named[slot]++;
                char text[900];size_t used=0;text[0]=0;
                for(unsigned i=0;i<20 && used<sizeof text-80;i++) {
                    uint32_t heap=word(model,0x21c+0x88*i),length=word(model,0x21c+0x88*i+0x84);char name[48]={0};
                    if(!length || !rd(model+0x21c+0x88*i+4,name,sizeof name-1))continue;
                    for(unsigned k=0;k<sizeof name-1 && name[k];k++)if(name[k]<32 || name[k]>126)name[k]='?';
                    used+=(size_t)snprintf(text+used,sizeof text-used," %u:%u:%s",i,heap,name);
                }
                rt_log("native companions: %s: animation sets of slot %u actor %08x model %llx (index:heap:name):%s",side,slot,handle,(unsigned long long)model,text);}
        }
        rt_log("native companions: %s: movement diag slot %u actor %08x flags %08x object %llx local %u moved %.2f m in 2 s; +0x128: %08x %08x %08x %08x %08x %08x %08x %08x | +0x148: %08x %08x %08x %08x %08x %08x %08x %08x | +0x168: %08x %08x %08x %08x %08x %08x %08x %08x | +0x188: %08x %08x %08x %08x %08x %08x %08x %08x",
            side,slot,handle,flags,(unsigned long long)field(object,0x20),mine,moved,
            w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],w[8],w[9],w[10],w[11],w[12],w[13],w[14],w[15],w[16],w[17],w[18],w[19],w[20],w[21],w[22],w[23],w[24],w[25],w[26],w[27],w[28],w[29],w[30],w[31]);
    }
}
/* A member taken out of the party in Active Members (friend's test
   2026-12-21: the copy on the other game stood still and stayed after the
   host removed members, and the members put back later were out of step).
   The object of an emptied slot was simply no longer updated, so the other
   game kept the copy it had built for it. The original's word for "this
   actor is gone" is the object's state 2 (coop_native_presence.h): the owner
   sets it through the online interface, 0x447610(interface, 3, object pair,
   2), as coop_native_players.c presence does for the player's own object and
   host_skell above for a slot without a Skell. The object's update goes on
   running so that the state block is sent, and the slot's Skell object is
   given state 2 by host_skell (the emptied slot names no Skell). The
   receiving game removes the copy (xcx_native_companions_tick, guest_gone).
   The object is kept: a member put in the slot later takes it again
   (host_member_back). */
static int object_update(Cpu *c,Owned *o,unsigned slot,uint64_t interface) {
    uint8_t before=0,after=0;
    if(field(o->object,0)!=PLAYER_VTABLE || field(o->object,0x20)!=o->id || !rd(o->object+0x1a5c,&before,1)){host_fail(o,slot,"object identity before its update");return 0;}
    /* The other game raises the member's appearance revision in the read that
       brings a new block version, and posts the rebuild only at its next read
       of the object (0x43ebbc). A member standing still publishes nothing
       more, and the rebuild stayed owed (guest log 20261221: Lin's new shield,
       "block version 1 (before this read 0), revision 0" and no read after
       it). The state block is marked changed 30 and 120 updates after a new
       block, as the original update marks it (0x43e18c: orr 2 into object
       +0x78), and as coop_native_players.c gear_refresh does for the player. */
    o->updates++;
    for(unsigned k=0;k<2;k++)if(o->follow[k] && o->updates==o->follow[k]) {
        o->follow[k]=0;
        *(volatile uint32_t *)(uintptr_t)(o->object+0x78)=word(o->object,0x78)|2u;
    }
    (void)call(c,MAIN(0x43e140),1,o->object,0,0,0,0,0);
    if(!rd(o->object+0x1a5c,&after,1) || after!=(uint8_t)(before+1)){host_fail(o,slot,"the object's update did not run");return 0;}
    /* As for the player's object: while the interface's events byte is
       clear the original does not record the last posted state, and the
       state block would be marked on every update. */
    uint8_t events=1;uint16_t state=0;uint32_t posted=0;
    if(rd(interface+0x21,&events,1) && !events && rd(o->object+0x64,&state,2) && rd(o->object+0x1a50,&posted,4) && posted!=state)
        *(volatile uint32_t *)(uintptr_t)(o->object+0x1a50)=state;
    return 1;
}
static int set_state(Cpu *c,Owned *o,uint64_t interface,unsigned state,uint16_t *before,uint16_t *after) {
    if(!o->scratch || field(o->object,0)!=PLAYER_VTABLE || field(o->object,0x20)!=o->id || !rd(o->object+0x64,before,2) ||
       field(field(interface,0),0x78)!=MAIN(0x447610) || !rt_dispatch_lookup(MAIN(0x447610)))return 0;
    uint64_t pair=(uint64_t)(uintptr_t)(o->scratch+0x60);
    memcpy(o->scratch+0x60,&o->object,8);memcpy(o->scratch+0x68,&o->control,8);
    (void)call(c,MAIN(0x447610),4,interface,3,pair,state,0,0);
    (void)rd(o->object+0x64,after,2);
    return 1;
}
static void host_member_gone(Cpu *c,Owned *o,unsigned slot,uint64_t interface,unsigned role) {
    if(!o->gone) {
        uint16_t before=0,after=0;
        if(!set_state(c,o,interface,XCX_NATIVE_PRESENCE_GONE_STATE,&before,&after))return;   /* tried again at the next update */
        o->gone=1;o->present_state=before;
        /* The member's actor is gone with it: a member put in the slot later
           has a new actor, which takes the object as after a world reset. */
        o->handle=0;memset(&o->binding,0,sizeof o->binding);o->refusals=0;
        rt_log("native companions: host: party slot %u: the slot's member was taken out of the party; object %llx state %u -> %u by the original setter 0x447610 (gone), its update goes on",
            slot,(unsigned long long)o->id,(unsigned)before,(unsigned)after);
    }
    host_skell(c,o,slot,interface,role);
    (void)object_update(c,o,slot,interface);
}
static void host_member_back(Cpu *c,Owned *o,unsigned slot,uint64_t interface) {
    uint16_t before=0,after=0;
    if(!set_state(c,o,interface,o->present_state?o->present_state:1,&before,&after))return;
    o->gone=0;
    char name[32]={0};uint64_t characters=field(MAIN(0x1f90530),0);
    if(characters)(void)rd(characters+0x510+UINT64_C(0x748)*slot,name,sizeof name-1);
    for(unsigned k=0;k<sizeof name-1 && name[k];k++)if(name[k]<32 || name[k]>126)name[k]='?';
    rt_log("native companions: host: party slot %u: %s was put in the slot; object %llx state %u -> %u by the original setter 0x447610 (back)",
        slot,name,(unsigned long long)o->id,(unsigned)before,(unsigned)after);
}
void xcx_native_companions_publish(Cpu *c,uint64_t interface,unsigned role) {
    if(!c || !interface || role!=1 || !enabled())return;   /* the host's companions are the shared ones */
    if(atomic_flag_test_and_set_explicit(&host_lock,memory_order_acquire))return;
    host_role=role;
    movement_diag(c,"host");skell_hp_watch("host");skell_animation_changes(c,"host");animation_array_watch("host");request_list_watch("host");
    {   /* V357 EXPERIMENT, diagnostic only (Active Members is greyed out for the
           host while a guest is connected; V355: not the session question;
           V356: not the party record's mode getter). native_party_probe =
           mode | state | both with native_party_probe_ticks = A-B: inside the
           tick window the other player's slot shows a follower's record mode
           (2 for 0x20) and/or backing state (2 for 4) on the host, and gets
           its own values back after it, to see in the menu which datum the
           entry depends on. Not set in any launcher. */
        static int kind=-1;static long long from=-2,to=-2;static int applied;static uint8_t saved_mode,saved_state;
        if(kind<0) {
            const char *v=cfg_get("XCX_NATIVE_PARTY_PROBE"),*w=cfg_get("XCX_NATIVE_PARTY_PROBE_TICKS");
            kind=v && !strcmp(v,"mode")?1:v && !strcmp(v,"state")?2:v && !strcmp(v,"both")?3:0;
            if(!kind || !w || sscanf(w,"%lld-%lld",&from,&to)!=2)kind=0;
            if(kind)rt_log("native companions: host: EXPERIMENT native_party_probe %d in ticks %lld to %lld",kind,from,to);
        }
        if(kind) {
            long long tick=(long long)frame_step_ticks();unsigned rs=xcx_native_player_flow_slot();
            uint64_t characters=field(MAIN(0x1f90530),0);
            uint64_t mode_at=characters+0x28+0xb0*rs+0x12,state_at=characters+0x510+UINT64_C(0x748)*rs+0x78;
            if(characters && !applied && tick>=from && tick<=to && rd(mode_at,&saved_mode,1) && rd(state_at,&saved_state,1) && saved_mode==0x20) {
                applied=1;
                if(kind&1)*(volatile uint8_t *)(uintptr_t)mode_at=2;
                if(kind&2)*(volatile uint8_t *)(uintptr_t)state_at=2;
                rt_log("native companions: host: EXPERIMENT tick %lld: slot %u record mode %u -> %u, backing state %u -> %u",tick,rs,saved_mode,(kind&1)?2u:saved_mode,saved_state,(kind&2)?2u:saved_state);
            } else if(characters && applied==1 && tick>to) {
                applied=2;
                *(volatile uint8_t *)(uintptr_t)mode_at=saved_mode;*(volatile uint8_t *)(uintptr_t)state_at=saved_state;
                rt_log("native companions: host: EXPERIMENT tick %lld: slot %u record mode and backing state put back (%u, %u)",tick,rs,saved_mode,saved_state);
            }
        }
    }
    unsigned remote_slot=xcx_native_player_flow_slot();
    for(unsigned slot=1;slot<XCX_PARTY_SLOTS;slot++) {
        Owned *o=&owned[slot];
        if(o->fault)continue;
        uint32_t handle=word(PARTY,0xc+0x14*slot);uint64_t actor=resolve(handle);unsigned mode=slot_mode(slot);
        if(!xcx_native_companion_published(slot,remote_slot,mode,actor!=0)) {
            /* A slot without a member (record mode 0, no actor) whose object
               was published: the member was taken out in Active Members. */
            if(o->object && slot!=remote_slot && !mode && !handle)host_member_gone(c,o,slot,interface,role);
            continue;
        }
        if(!o->created){host_create(c,o,slot,interface,role,actor,handle);continue;}
        /* V325 (run native-auto-v324-20261125-082659: after the host's fast
           travel nothing more was published for its followers; the world
           reset had built new actors with new handles and this loop kept
           waiting for the old ones). As for the player's own object
           (coop_native_players.c, "world rebind"): the object is kept and
           its binding is reset, so the attach runs again at the new
           actor's update. A new actor holds no object yet (+0x1c8, +0x1d0). */
        if(o->object && handle!=o->handle && !field(actor,0x1c8) && !field(actor,0x1d0)) {
            rt_log("native companions: host: party slot %u: follower actor %08x -> %08x (world reset); object %llx kept, binding reset",
                slot,o->handle,handle,(unsigned long long)o->id);
            o->handle=handle;memset(&o->binding,0,sizeof o->binding);o->refusals=0;
        }
        if(o->object && handle==o->handle) {
            /* V365 (user's V364 session native-manual-v364-companions-split-
               20261125-151404274-49532: the host changed Lin and Hope for
               Elma and H.B. in Active Members; its objects were kept and
               rebound and went on carrying the first members' character
               blocks, so the guest kept Lin and Hope). The slot's block is
               another character's: the original setter is given it, as at
               creation and as the owner's refresh 0x462c80 does; the
               object's update below publishes it. The whole block is compared
               (0x348 bytes), not only the name at its start, so a member's
               gear changed in the menus is sent as well (friend's test
               2026-12-21, coop_native_players.c gear_refresh for the player). */
            uint64_t characters=field(MAIN(0x1f90530),0),block=characters?characters+0x510+UINT64_C(0x748)*slot:0;unsigned char now_id[sizeof o->identity];
            if(block && o->identity_known && o->scratch && rd(block,now_id,sizeof now_id) && memcmp(now_id,o->identity,sizeof now_id)) {
                uint64_t output=(uint64_t)(uintptr_t)(o->scratch+0x60);
                memcpy(o->scratch+0x60,&o->object,8);memcpy(o->scratch+0x68,&o->control,8);
                (void)call(c,MAIN(0x449710),4,interface,3,output,block,0,0);
                int same_member=!memcmp(now_id,o->identity,0x40);
                char name[32]={0};(void)rd(block,name,sizeof name-1);
                for(unsigned k=0;k<sizeof name-1 && name[k];k++)if(name[k]<32 || name[k]>126)name[k]='?';
                unsigned char in_object[sizeof o->identity]={0};(void)rd(o->object+0x218,in_object,sizeof in_object);
                rt_log("native companions: host: party slot %u: %s %s; object %llx given its character block by the original 0x449710 (object +0x218 %s the block)",
                    slot,same_member?"the gear changed of":"the slot's member is now",name,(unsigned long long)o->id,memcmp(in_object,now_id,sizeof now_id)?"differs from":"equals");
                memcpy(o->identity,now_id,sizeof now_id);
                o->follow[0]=o->updates+30;o->follow[1]=o->updates+120;
            }
        }
        if(o->object) {   /* V403, read-only: the block version and revision of the host's own object. */
            static uint8_t hv[XCX_PARTY_SLOTS][2];static unsigned hl;uint8_t v[2]={0};
            (void)rd(o->object+0x560,&v[0],1);(void)rd(o->object+0x569,&v[1],1);
            if(memcmp(v,hv[slot],2) && hl<200){memcpy(hv[slot],v,2);hl++;
                rt_log("native companions: host: tick %llu slot %u object %llx: block version %u, revision %u",(unsigned long long)frame_step_ticks(),slot,(unsigned long long)o->id,v[0],v[1]);}
        }
        /* After the new member's character block above, so that the other
           game builds the member who is there now. */
        if(o->object && o->gone && handle==o->handle)host_member_back(c,o,slot,interface);
        if(o->object)host_skell(c,o,slot,interface,role);
        /* V308: the update does not wait for the attach (it publishes the
           character block and the state; the actor feeds position and the
           rest once it holds the object). */
        if(!o->object || handle!=o->handle)continue;
        /* The object's own update, once per session update, as for the
           player's object (coop_native_players.c publish). */
        if(!object_update(c,o,slot,interface))continue;
        if(!o->logged_update){o->logged_update=1;
            float p[3]={0},q[3]={0};(void)rd(actor+0x50,p,12);(void)rd(o->object+0xe8,q,12);
            rt_log("native companions: host: party slot %u: the object's own update 0x43e140 runs each session update; actor %.1f %.1f %.1f object %.1f %.1f %.1f",
                slot,p[0],p[1],p[2],q[0],q[1],q[2]);}
    }
    atomic_flag_clear_explicit(&host_lock,memory_order_release);
}
void xcx_native_companions_actor(Cpu *c,uint64_t actor,float dt) {
    if(!c || !host_role || !isfinite(dt) || dt<=0)return;
    for(unsigned slot=1;slot<XCX_PARTY_SLOTS;slot++) {
        Owned *o=&owned[slot];
        /* V311: the follower's Skell actor takes its Skell object the same way. */
        if(o->skell_object && !o->skell_fault && !o->skell_binding.attempted && word(PARTY,0x10+0x14*slot)==o->skell_handle &&
           resolve(o->skell_handle)==actor) {
            if(atomic_flag_test_and_set_explicit(&host_lock,memory_order_acquire))return;
            XcxNativePlayerBinding sb={.actor=actor,.component=field(actor,0x1d8),.object=o->skell_object,.control=o->skell_control,
                .native_id=o->skell_id,.local_peer=host_role,.guest_tls=c->tpidr,.handle=o->skell_handle,.character_slot=(int32_t)slot,
                .skell=1,.control_vtable=field(o->skell_control,0)};
            int sr=xcx_native_player_binding_attach(1,&o->skell_binding,c,actor,&sb,rd,resolve);
            if(sr==XCX_NATIVE_PLAYER_BINDING_GUARD) {
                if(o->skell_refusals<6 || !(o->skell_refusals&255)) {
                    uint32_t flags=0;(void)rd(actor+0xd0,&flags,4);
                    rt_log("native companions: host: party slot %u: Skell attach not yet possible (%s; actor flags %08x); tried again at its next update, attempt %u",
                        slot,xcx_native_player_binding_guard(),flags,o->skell_refusals+1);
                }
                o->skell_refusals++;memset(&o->skell_binding,0,sizeof o->skell_binding);
            } else {
                rt_log("native companions: host: party slot %u: Skell attach result %d phase %u after %u refusal(s)",slot,sr,o->skell_binding.phase,o->skell_refusals);
                if(sr!=1)o->skell_fault=1;
            }
            atomic_flag_clear_explicit(&host_lock,memory_order_release);
            return;
        }
        if(!o->object || o->fault || o->binding.attempted)continue;
        uint32_t handle=word(PARTY,0xc+0x14*slot);
        if(handle!=o->handle || resolve(handle)!=actor)continue;
        if(atomic_flag_test_and_set_explicit(&host_lock,memory_order_acquire))return;
        uint8_t selector=1;(void)rd(PARTY+0x16+0x14*slot,&selector,1);
        XcxNativePlayerBinding b={.actor=actor,.component=field(actor,0x1d8),.object=o->object,.control=o->control,
            .native_id=o->id,.local_peer=host_role,.guest_tls=c->tpidr,.handle=handle,.character_slot=(int32_t)slot,.riding=!selector,.follower=1};
        int r=xcx_native_player_binding_attach(1,&o->binding,c,actor,&b,rd,resolve);
        if(r==XCX_NATIVE_PLAYER_BINDING_GUARD) {
            if(o->refusals<6 || !(o->refusals&255)) {
                uint32_t flags=0;(void)rd(actor+0xd0,&flags,4);
                rt_log("native companions: host: party slot %u: attach not yet possible (%s; actor flags %08x riding %u); tried again at the actor's next update, attempt %u",
                    slot,xcx_native_player_binding_guard(),flags,!selector,o->refusals+1);
            }
            o->refusals++;memset(&o->binding,0,sizeof o->binding);
        } else {
            rt_log("native companions: host: party slot %u: attach result %d phase %u component %llx riding %u after %u refusal(s)",
                slot,r,o->binding.phase,(unsigned long long)o->binding.binding.component,!selector,o->refusals);
            if(r!=1)host_fail(o,slot,"the attach of the object to the follower's actor");
        }
        atomic_flag_clear_explicit(&host_lock,memory_order_release);
        return;
    }
}

/* --------------------------------------------------------------- guest -- */
typedef struct Received {
    uint64_t object,control,id;
    unsigned slot;              /* this game's party slot for it, 1 to 3 */
    int sender_slot;
    unsigned attempted,ready,fault,begun,rebinds,ended_reports;
    /* V392: the copy's character seen on foot with the active-body bit clear
       (see activate_on_foot): updates counted, original calls made, handle. */
    unsigned inactive_updates,activations;uint32_t inactive_handle;
    uint64_t next_ms;const char *reason;
    XcxNativePlayerSlotState reservation;
    /* V365: the start of the character block (the name field, object
       +0x218) last reported; a change means the host put another member in
       the slot. Read-only (V367). */
    unsigned char identity[0x40];unsigned identity_known;
    /* The host took the slot's member out of its party (object state 2,
       guest_gone): 1 while the copy stands, 2 once it is removed; when it
       happened, whether the removal was asked for, and when the state came
       back (the creation is asked for after a delay, guest tick). */
    unsigned gone,retire_asked;uint64_t gone_ms,back_ms;
} Received;
static Received received[XCX_PARTY_SLOTS];   /* indexed by this game's slot */
/* V430 (user's V428 session: the copies of the host's Skell followers did not
   animate their attacks on the guest, which they did through V397; user
   directive 2026-11-26: tell the scripted follow behaviour from the combat
   animation requests, neither enable nor block both). V426 kept the follower
   characters' behaviour request (action record 0x13) out of the queue, which
   took every behaviour from the copies, the ones a fight uses too. What made
   a copy run in place was one thing the behaviour does on the receiving game:
   its move tasks hand the copy a movement input through 0x1ee8ec(actor,
   target, speed) (V422: 0x24a648 <- 0x1ee8ec <- 0x47098 <- 0x413f0 <- 0x4bc38;
   every caller of 0x1ee8ec is a behaviour task, 0x41720 to 0x47ea0), beside
   the input the copy's update takes from the owner's object. The original
   has no AI follower in a session, so it never has a behaviour and an
   owner's object steering one part. On the game that received the follower,
   where it walks is the owner's: that one call is left out for the actor of
   a received follower, and the request record is queued again, so the copy's
   agent runs the behaviour, its animations and actions, as through V397.
   native_copy_behaviour_move = original lets the call through. */
int xcx_native_companions_behaviour_move(Cpu *c) {
    static int setting=-1;static unsigned left_out;
    if(!c)return 0;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_COPY_BEHAVIOUR_MOVE");setting=!(v && !strcmp(v,"original"));
        rt_log("native companions: a behaviour's movement input for the copy of the other game's follower: %s (native_copy_behaviour_move)",setting?"left out, the owner's object steers it":"handed over as the original does");}
    if(!setting)return 0;
    uint64_t actor=c->x[0],held=field(actor,0x1c8);
    {   /* V448, read-only: the same call for the Skell of a party slot other than this game's own
           (a behaviour agent steering a Skell copy), counted per slot. Nothing is left out. */
        static unsigned skell_calls[XCX_PARTY_SLOTS];
        for(unsigned k=1;k<XCX_PARTY_SLOTS;k++){uint32_t h=word(PARTY,0x10+0x14*k);
            if(!h || resolve(h)!=actor)continue;
            skell_calls[k]++;
            if(skell_calls[k]<=8 || !(skell_calls[k]%300)){float speed=0;memcpy(&speed,&c->v[0],4);
                rt_log("native companions: ms %llu party slot %u Skell %08x (received follower here: %d): a behaviour's movement input, speed %.2f, target %llx, call %u; handed over (read-only)",
                    (unsigned long long)plat_now_ms(),k,h,received[k].object!=0,(double)speed,(unsigned long long)c->x[1],skell_calls[k]);}
            break;}
    }
    if(!held)return 0;
    for(unsigned k=1;k<XCX_PARTY_SLOTS;k++)if(received[k].object && received[k].object==held) {
        uint8_t kind=0;(void)rd(actor+0xb4,&kind,1);
        if(kind!=2)return 0;   /* the follower's character; a Skell's behaviour is not touched */
        left_out++;
        if(left_out<=6 || !(left_out%2000)){float speed=0;memcpy(&speed,&c->v[0],4);
            rt_log("native companions: guest: party slot %u (the host's follower %llx): its behaviour's movement input, speed %.2f, is left out, call %u; the owner's object steers the copy",
                k,(unsigned long long)received[k].id,(double)speed,left_out);}
        c->x[0]=0;return 1;
    }
    return 0;
}
/* V448, read-only (the guest's copy of a follower's Skell stays in animation 46
   from its owner's take-off to the landing): every event handed to the common
   handler 0x196400(component, event) of a party slot's Skell, on both games,
   so the events a follower's Skell handles on its owner's game can be laid
   beside the events its copy handles on the other game. The event's number is
   its first word. Repeats of one number are counted, not printed. */
int xcx_native_companions_skell_event(Cpu *c) {
    static unsigned lines,last[XCX_PARTY_SLOTS],repeats[XCX_PARTY_SLOTS];
    if(!c || lines>=8000)return 0;
    uint64_t component=c->x[0],event=c->x[1];uint32_t words[8]={0},handle=0;
    if(component<0x10000 || event<0x10000 || !rd(event,words,sizeof words) || !rd(component+8,&handle,4))return 0;
    uint64_t cached=field(component,0x10);
    for(unsigned slot=0;slot<XCX_PARTY_SLOTS;slot++) {
        uint32_t h=word(PARTY,0x10+0x14*slot);
        if(!h || (h!=handle && (!cached || resolve(h)!=cached)))continue;
        if(words[0]==last[slot] && ++repeats[slot]%200)return 0;
        if(words[0]!=last[slot])repeats[slot]=0;
        last[slot]=words[0];lines++;
        rt_log("native companions: Skell event: ms %llu party slot %u Skell %08x (received follower here: %d) event %x words %08x %08x %08x %08x %08x %08x %08x, repeat %u",
            (unsigned long long)plat_now_ms(),slot,h,slot && received[slot].object!=0,words[0],words[1],words[2],words[3],words[4],words[5],words[6],words[7],repeats[slot]);
        return 0;
    }
    return 0;
}
static atomic_flag guest_lock=ATOMIC_FLAG_INIT;

unsigned xcx_native_companions_local_slot(int sender_slot) {
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(received[i].object && received[i].sender_slot==sender_slot)return i;
    return 0;
}
/* Host: the ids of the objects this game published for its followers and
   their Skells (coop_native_action_drain.c forwards their action records). */
unsigned xcx_native_companions_source_ids(uint64_t *out,unsigned max) {
    unsigned n=0;
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++) {
        if(owned[i].object && owned[i].id && n<max)out[n++]=owned[i].id;
        if(owned[i].skell_object && owned[i].skell_id && n<max)out[n++]=owned[i].skell_id;
    }
    return n;
}
/* Host: whether this network id is the object of one of this game's followers (the character, not its Skell). */
int xcx_native_companions_is_follower_character(uint64_t id) {
    if(!id)return 0;
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(owned[i].object && owned[i].id==id)return 1;
    return 0;
}
int xcx_native_companions_is_follower_skell(uint64_t id) {
    if(!id)return 0;
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(owned[i].skell_object && owned[i].skell_id==id)return 1;
    return 0;
}
/* V451 (user's V447 session 2026-11-27: on the guest the copy of a follower's
   Skell stays in the jump animation 46 from its owner's take-off to the
   landing; runs native-auto-v449-20261127-180707 and -v450-20261127-181319).
   A Skell's flight phases are event 0x29 (payload 0, 1 or 2) at its
   component. For a Skell a human drives the original posts it with
   0x1f0650(actor, 0x29, payload) (0x1a08f8, 0x2041a0 to 0x208644), which puts
   it into the component's queue (0x1fdbfc) and publishes it as an event
   record (0x1f0700 -> 0x456bd8), so the Skell's copy on the other game
   handles the same event. For a Skell its AI drives, the behaviour task
   (0x48050) and the component itself (0x19bf24) call only the local queue,
   0x1fdbfc(component, 0x29, payload): nothing is published (V450 readout: no
   record 0x29 of a follower's Skell reaches the sender's queue, while every
   0x29 of the host's own Skell does), and the copy, which received the jump
   (0x10, published), never hears of the flight. The original has no AI
   follower in a session, so nothing in it needs these published.
   For a Skell of this game's own followers that has a network object, an
   event 0x29 that reaches the local queue from anywhere but 0x1f0650 is also
   published by the original's own second half of 0x1f0650: the animation
   number from 0x1f81a0(part) and 0x1f0700(actor, record). Nothing is held,
   changed or left out; the local queue call runs as before.
   native_follower_skell_events = original publishes nothing more. */
/* V452, read-only: which way each event of a party member or party Skell takes
   into its component's queue, on both games: through the publishing 0x1f0650
   (return address 0x1f067c) or through a call of the local queue alone, with
   the caller. Slot 0 is this game's own player and Skell (what the original
   does for a human), the other slots its followers or the received members.
   The first 30 of each (slot, kind, event, way) and every 100th are printed. */
static void local_event_readout(Cpu *c,uint32_t event,int published) {
    static struct { uint32_t key;unsigned count; } seen[160];static unsigned used,lines;
    uint64_t component=c->x[0];uint32_t handle=0;
    if(lines>=9000 || component<0x10000 || !rd(component+8,&handle,4) || !handle)return;
    for(unsigned k=0;k<XCX_PARTY_SLOTS;k++)for(unsigned kind=0;kind<2;kind++) {
        if(word(PARTY,(kind?0x10:0xc)+0x14*k)!=handle)continue;
        uint32_t key=k<<28|kind<<24|(uint32_t)(published!=0)<<20|(event&0xffffu);unsigned i=0;
        while(i<used && seen[i].key!=key)i++;
        if(i==used){if(used==160)return;seen[used].key=key;seen[used].count=0;used++;}
        unsigned n=++seen[i].count;
        if(n>30 && n%100)return;
        lines++;
        rt_log("native companions: event way: ms %llu party slot %u %s %08x (follower of this game %d, received here %d) event %x payload %llx: %s, caller main+%llx, count %u",
            (unsigned long long)plat_now_ms(),k,kind?"Skell":"character",handle,k && owned[k].object!=0,k && received[k].object!=0,event,(unsigned long long)c->x[2],
            published?"published by 0x1f0650":"local queue only",(unsigned long long)(c->x[30]>MOD_MAIN_BASE?c->x[30]-MOD_MAIN_BASE:c->x[30]),n);
        return;
    }
}
int xcx_native_companions_skell_local_event(Cpu *c) {
    if(!c)return 0;
    local_event_readout(c,(uint32_t)c->x[1],c->x[30]==MAIN(0x1f067c));
    /* V453 (run native-auto-v452-20261127-190024, a Skell fight with the host's two followers;
       "event way" lines): the same holds for three more events of an AI-driven Skell. The
       behaviour script's commands put them into the local queue alone, and the control code
       of a human-driven Skell posts the same event numbers with the same payload through the
       publishing 0x1f0650:
         event 2, payload 0 (attack the target; the handler derives 0x14, draw, from it):
           AI 0x3c7c40, human 0x204e14;
         event 0x2c, payload = the Art's number: AI 0x3c7c40 and 0x3c78a0, human 0x204ad4;
         event 1, payload 0 (stop, put the weapons away): AI 0x3c7ca4, human 0x205244;
         event 0x29 (V451): AI 0x4805c and 0x482fc, human 0x1a0904 and 0x2041ac to 0x208650.
       In that run the copies of the followers' Skells handled none of the owner's 2, 0x14,
       0x2c and 1 (the host's own Skell's copy all of them) and did not play the draw 168, the
       Arts 378 and 514 or the stop 170. Only these events and only from these callers: events
       a component makes for itself on every game (0x17 from 0x24c5d0, 0x1a from 0x24c5c0, 0x5d
       from 0x1ef584) are left alone, and the copies' own agents post nothing (no such caller
       on the guest). */
    /* V459 (user's V458 session native-manual-v458-recording-20261127-230715886-19368, a new
       game, the scene after which the time of day is morning: "Elma got stuck in a falling
       animation" on the guest; recording 2026-11-27 23-08-10, its last seconds). Host log,
       "event way" lines: the host's own character: event 0x46 at ms 190602789 and the
       landing 0x47 at 190605095, both through the publishing 0x1f0650. Elma, its follower:
       0x46 at 190603488 through 0x1f0650, and at 190605093 event 0x5a from the behaviour
       task 0x44df0 into the local queue alone, no 0x47. The copy on the guest received the
       start of the fall and nothing that ends it. (Earlier in the session Elma's fall ended
       with a published 0x47 and her copy landed.) As for a follower's Skell above: this one
       event from this one call site is also published by the original's 0x1f0700 for this
       game's follower characters. The copies' own agents did not post it (no such line on
       the guest). */
    if((uint32_t)c->x[1]==0x5a && c->x[30]==MAIN(0x44df4)) {
        static int on=-1;static unsigned sent;
        if(on<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_SKELL_EVENTS");on=!(v && !strcmp(v,"original"));}
        uint64_t component=c->x[0],payload=c->x[2];uint32_t handle=0;
        if(!on || component<0x10000 || !rd(component+8,&handle,4) || !rt_dispatch_lookup(MAIN(0x1f0700)) || !rt_dispatch_lookup(MAIN(0x1f81a0)))return 0;
        uint64_t cached=field(component,0x10);
        for(unsigned k=1;k<XCX_PARTY_SLOTS;k++) {
            if(!owned[k].object || !owned[k].id)continue;
            uint32_t h=word(PARTY,0xc+0x14*k);uint64_t actor=h?resolve(h):0;
            if(!actor || (h!=handle && actor!=cached))continue;
            if(field(actor,0x1e0)!=component || !field(actor,0x1d0) || (word(actor,0xd0)&0x40u))return 0;
            struct { uint32_t event;uint16_t animation,unused;uint64_t payload;uint32_t zero,unused2; } record={0x5a,0xffff,0,payload,0,0};
            uint64_t part=field(actor,0x1f8);
            if(part)record.animation=(uint16_t)call(c,MAIN(0x1f81a0),1,part,0,0,0,0,0);
            (void)call(c,MAIN(0x1f0700),2,actor,(uint64_t)(uintptr_t)&record,0,0,0,0);
            sent++;
            if(sent<=12 || !(sent%200))
                rt_log("native companions: host: ms %llu party slot %u follower character %llx: local event 5a payload %llu animation %u from main+44df4 also published (0x1f0700), %u so far",
                    (unsigned long long)plat_now_ms(),k,(unsigned long long)owned[k].id,(unsigned long long)payload,(unsigned)record.animation,sent);
            return 0;
        }
        return 0;
    }
    static const struct { uint32_t event;uint64_t returns_to; } ways[]={
        {0x29,0x48060},{0x29,0x48300},{2,0x3c7c44},{0x2c,0x3c7c44},{0x2c,0x3c78a4},{1,0x3c7ca8}};
    uint32_t event=(uint32_t)c->x[1];unsigned way=0;
    while(way<sizeof ways/sizeof ways[0] && (ways[way].event!=event || MOD_MAIN_BASE+ways[way].returns_to!=c->x[30]))way++;
    if(way==sizeof ways/sizeof ways[0])return 0;
    static int setting=-1;static unsigned published,mismatch;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_FOLLOWER_SKELL_EVENTS");setting=!(v && !strcmp(v,"original"));
        rt_log("native companions: events the original's AI posts only locally for a Skell it drives (attack 2, Art 0x2c, stop 1, flight 0x29): %s for this game's follower Skells (native_follower_skell_events)",
            setting?"also published by the original's publisher 0x1f0700":"left local as the original does");}
    if(!setting || !rt_dispatch_lookup(MAIN(0x1f0700)) || !rt_dispatch_lookup(MAIN(0x1f81a0)))return 0;
    uint64_t component=c->x[0],payload=c->x[2];uint32_t handle=0;
    if(component<0x10000 || !rd(component+8,&handle,4))return 0;
    uint64_t cached=field(component,0x10);
    for(unsigned k=1;k<XCX_PARTY_SLOTS;k++) {
        if(!owned[k].skell_object || !owned[k].skell_id)continue;
        uint32_t h=word(PARTY,0x10+0x14*k);uint64_t actor=h?resolve(h):0;
        if(!actor || (h!=handle && actor!=cached))continue;
        if(field(actor,0x1e0)!=component || !field(actor,0x1d0) || (word(actor,0xd0)&0x40u)) {   /* the actor's own event component; a network object; not a copy (bit 6, as 0x1a08f0) */
            if(mismatch<4){mismatch++;rt_log("native companions: host: party slot %u Skell %08x: local event not published: component %llx of actor %llx (its +0x1e0 %llx), network holder %llx, flags %08x",
                k,h,(unsigned long long)component,(unsigned long long)actor,(unsigned long long)field(actor,0x1e0),(unsigned long long)field(actor,0x1d0),word(actor,0xd0));}
            return 0;
        }
        struct { uint32_t event;uint16_t animation,unused;uint64_t payload;uint32_t zero,unused2; } record={event,0xffff,0,payload,0,0};
        uint64_t part=field(actor,0x1f8);
        if(part)record.animation=(uint16_t)call(c,MAIN(0x1f81a0),1,part,0,0,0,0,0);
        (void)call(c,MAIN(0x1f0700),2,actor,(uint64_t)(uintptr_t)&record,0,0,0,0);
        published++;
        if(published<=40 || !(published%200))
            rt_log("native companions: host: ms %llu party slot %u follower Skell %llx: local event %x payload %llu animation %u from main+%llx also published (0x1f0700), %u so far",
                (unsigned long long)plat_now_ms(),k,(unsigned long long)owned[k].skell_id,event,(unsigned long long)payload,(unsigned)record.animation,
                (unsigned long long)(c->x[30]>MOD_MAIN_BASE?c->x[30]-MOD_MAIN_BASE:c->x[30]),published);
        return 0;
    }
    return 0;
}
/* V454 (runs native-auto-v453-20261127-190736 and -191612, a Skell fight with
   the host's two followers). The Art starts (event 0x2c) of a follower's
   Skell reached the other game and most were turned away there. The
   receiver of an event record asks the copy's component whether it takes the
   event (0x441434 -> 0x1f07dc -> 0x1fdd08 -> virtual +0x88, for a Skell
   0x195a28); for 0x2c the answer is no while one of 17 events is waiting in
   the copy's queue (list at 0x1d80f44, question 0x192730), one of them 0x5d,
   "the target was set". The receiver of a behaviour request (record 0x13,
   0x441bc0) sets the copy's target with 0x1ef3fc(actor, target) at 0x441c20
   for every request, and 0x1ef3fc posts 0x5d whether the target changed or
   not (0x1ef57c). An AI asks a behaviour right before each Art, so the copy
   had a 0x5d waiting when the Art start arrived: of 15 and 11 Art starts the
   copies took 4 and 5, each one a start with no request just before it; with
   the requests kept off the wire the copies took 29 of 29 and 20 of 20. On
   the owner's game the target is set when it changes (4 events 0x5d per
   Skell in the same fight against 28 and 24 on the copies). The original has
   an AI actor's Arts made by the copy's own agent, never received as events,
   so nothing in it meets this.
   For the Skell of a received follower, the request receiver's call of
   0x1ef3fc is left out when the target it names is the one the copy has
   (actor +0x138): the call would change nothing but post the 0x5d. A request
   with another target sets it as before, every request still goes to the
   copy's agent (0x4dfc0), and target records (0x44149c) are not touched.
   native_copy_request_target = original makes every call. */
int xcx_native_companions_copy_target(Cpu *c) {
    if(!c || c->x[30]!=MAIN(0x441c24))return 0;
    static int setting=-1;static unsigned left_out;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_COPY_REQUEST_TARGET");setting=!(v && !strcmp(v,"original"));
        rt_log("native companions: a behaviour request that names the target a received follower's Skell already has: its set-target call 0x1ef3fc is %s (native_copy_request_target)",
            setting?"left out, so no 0x5d waits in the copy's queue":"made as the original does");}
    if(!setting)return 0;
    uint64_t actor=c->x[0];uint32_t target=0,current=0;uint8_t kind=0;
    if(actor<0x10000 || !rd(c->x[1],&target,4) || !rd(actor+0x138,&current,4) || target!=current || !rd(actor+0xb4,&kind,1) || kind!=4)return 0;   /* kind 4: a Skell (0x1ef430) */
    for(unsigned k=1;k<XCX_PARTY_SLOTS;k++) {
        if(!received[k].object)continue;
        uint32_t h=word(PARTY,0x10+0x14*k);
        if(!h || resolve(h)!=actor)continue;
        left_out++;
        if(left_out<=8 || !(left_out%200))
            rt_log("native companions: guest: ms %llu party slot %u Skell %08x: a behaviour request names its present target %08x; set-target call left out, %u so far",
                (unsigned long long)plat_now_ms(),k,h,target,left_out);
        c->x[0]=0;return 1;
    }
    return 0;
}
unsigned xcx_native_companions_slots(void) {
    unsigned mask=0;
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(received[i].object)mask|=1u<<i;
    return mask;
}
unsigned xcx_native_companions_reserved_slots(void) {
    unsigned mask=xcx_native_companions_slots();
    for (unsigned i=1;i<XCX_PARTY_SLOTS;i++)
        if (received[i].reservation.phase==XCX_NATIVE_SLOT_RESERVED) mask|=1u<<i;
    return mask;
}
static Received *known(uint64_t object) {
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++)if(received[i].object==object)return &received[i];
    return NULL;
}
int xcx_native_companions_post_read(Cpu *c,uint64_t object,uint64_t remote_player_id,unsigned other_peer,unsigned remote_player_slot) {
    if(!c || !object || !enabled())return 0;
    uint64_t control=field(object,0x10),id=field(object,0x20);int8_t slot=-1;uint8_t mine=1;
    if(field(object,0)!=PLAYER_VTABLE || field(object,8)!=object || object!=control+0x20 || !rd(object+0x1d8,&slot,1) || !rd(object+0x30,&mine,1))return 0;
    Received *r=known(object);
    if(!xcx_native_companion_received(field(object,0x28)==other_peer && !mine,remote_player_id && id==remote_player_id,r!=NULL,(int)slot))return 0;
    if(atomic_flag_test_and_set_explicit(&guest_lock,memory_order_acquire))return 1;
    if(!r) {
        /* Prefer the host's slot over the guest's offline party layout. */
        uint32_t handle[XCX_PARTY_SLOTS]={0},skell[XCX_PARTY_SLOTS]={0};uint8_t mode[XCX_PARTY_SLOTS]={0},state[XCX_PARTY_SLOTS]={0};
        uint64_t characters=field(MAIN(0x1f90530),0);
        for(unsigned i=0;characters && i<XCX_PARTY_SLOTS;i++) {
            (void)rd(PARTY+0xc+0x14*i,&handle[i],4);(void)rd(PARTY+0x10+0x14*i,&skell[i],4);
            (void)rd(characters+0x28+UINT64_C(0xb0)*i+0x12,&mode[i],1);(void)rd(characters+0x510+UINT64_C(0x748)*i+0x78,&state[i],1);
        }
        unsigned taken=(1u<<remote_player_slot)|xcx_native_companions_slots();
        unsigned chosen=characters?xcx_native_companion_slot_choose(slot,taken,handle,mode,state,skell):0;
        static unsigned no_slot;
        if(!chosen) {
            if(no_slot<4){no_slot++;rt_log("native companions: guest: a further player object %llx of the other game (sender slot %d) has no party slot left here; left as it is",(unsigned long long)id,(int)slot);}
            atomic_flag_clear_explicit(&guest_lock,memory_order_release);return 1;
        }
        if(call(c,MAIN(0x1732d30),1,control,0,0,0,0,0)!=control) {
            rt_log("native companions: guest: strong pin of the received object %llx failed; left as it is",(unsigned long long)id);
            atomic_flag_clear_explicit(&guest_lock,memory_order_release);return 1;
        }
        r=&received[chosen]; /* An offline reservation may already be in progress here. */
        r->object=object;r->control=control;r->id=id;r->slot=chosen;r->sender_slot=slot;
        rt_log("native companions: guest: player object %llx of the other game is a companion's (sender slot %d); party slot index %u chosen here (%s); party handles %08x %08x %08x %08x modes %u %u %u %u",
            (unsigned long long)id,(int)slot,chosen,
            xcx_native_party_slot_empty(handle[chosen],mode[chosen],state[chosen],skell[chosen])?"it holds nobody":"this game's own companion there is retired for the session",
            handle[0],handle[1],handle[2],handle[3],mode[0],mode[1],mode[2],mode[3]);
    }
    {   /* V403, read-only: the character block's version as this read left it (+0x560), the version
           before the read (+0x568, copied by the object's method +0x48 = 0x43eba4), the appearance
           revision (+0x569) and the revision the last creation event was posted for (+0x1a5d); the
           original's post-read 0x43ebbc raises the revision when the version changed in this read
           and posts creation event 0x4a (selector 4) when the revision is not the posted one. */
        static uint8_t last[XCX_PARTY_SLOTS][4];static unsigned lines;uint8_t v[4]={0};
        (void)rd(object+0x560,&v[0],1);(void)rd(object+0x568,&v[1],1);(void)rd(object+0x569,&v[2],1);(void)rd(object+0x1a5d,&v[3],1);
        if(r && r->slot<XCX_PARTY_SLOTS && memcmp(v,last[r->slot],4) && lines<300){memcpy(last[r->slot],v,4);lines++;
            rt_log("native companions: guest: post-read tick %llu slot %u object %llx: block version %u (before this read %u), revision %u, posted for %u",
                (unsigned long long)frame_step_ticks(),r->slot,(unsigned long long)id,v[0],v[1],v[2],v[3]);}
    }
    /* The object's slot is this game's slot before the original posts
       anything for it (the original setter marks the block when it changes). */
    if(slot!=(int8_t)r->slot)(void)call(c,MAIN(0x43e4c0),2,object,r->slot,0,0,0,0);
    atomic_flag_clear_explicit(&guest_lock,memory_order_release);
    return 1;
}
/* V392 (user 2026-11-26: the guest sees the host's companions run in place or
   slide, always after a change in Active Members, until a fast travel).

   Measured (V389 to V391, runs native-auto-v391-20261126-020233, -020619,
   -020847): a network copy takes its walking from the movement input its
   owner publishes (0x1ff830 -> setter 0x43e670; read by 0x1febb0 through
   getter 0x44d6c0 and handed to the action part by 0x1f8390): strength above
   0 starts the run, 0 plays the stop, for the other player's copy and for a
   companion's alike. The copy the original rebuilds after the host's object
   carried another member's character block does not follow it: its actor
   flags are 10000047 where every working copy has 1000004f, and its action
   part's object is not enabled (byte +0x20, the original's 0x1f8068). Bit 3
   of the flags is "this is the slot's active body": the original slot
   function 0x111d68(slot, 1, 0) sets it through 0xf94f8(actor, mode, ..)
   (0xf959c: orr 8) for the character on foot, and the original world setup
   calls 0x111d68 for every slot after it created the slot's actors
   (coop_native_skell.c, V225). Nothing calls it for a copy rebuilt in the
   middle of a session, and when it is called it skips an actor whose part
   has an object that is not enabled (0x111f3c..0x111f4c). A mission has no
   member change, so the original has no path that does this.

   Run native-auto-v392-20261126-021531: the rebuilt slot's selector is 0,
   "the Skell is the active body", although the new member has no Skell
   (party Skell handle 0), so the character is a hidden pilot of nothing.
   The selector travels between games only with boarding records
   (coop_native_skell.c, V225), and a member change sends none.

   While the owner reports the slot on foot (the transport heartbeat's riding
   slots, coop_native_skell.c V332; before the first report: while the slot
   holds no Skell), its character holds the host's object and its
   active-body bit has been clear for 150 session updates in which no
   companion and no received Skell was still being created, the original
   pair of a selector change is made, 0x1753ec(slot, 1) and 0x111d68(slot, 1, 0); if the slot function
   skipped the character, its own call 0xf94f8(actor, 0, part has no
   object) is made as it makes it (0x111f9c..0x111fb4). A slot whose
   character has the bit, or whose owner reports it riding (the Skell is the
   active body; coop_native_skell.c riding_reconcile), is never touched.
   native_companion_activate = off leaves the original alone. */
static void activate_on_foot(Cpu *c,Received *r,unsigned i,uint32_t handle,uint64_t actor) {
    static int setting=-1;
    if(setting<0){const char *v=cfg_get("XCX_NATIVE_COMPANION_ACTIVATE");setting=!(v && !strcmp(v,"off"));}
    uint32_t flags=0;uint8_t selector=0,kind=0;
    if(!setting || !rd(actor+0xd0,&flags,4) || !rd(actor+0xb4,&kind,1) || kind!=2 || !rd(PARTY+0xc+0x14*i+0xa,&selector,1))return;
    int rides=xcx_native_skell_owner_slot_rides(r->sender_slot);
    if(rides<0)rides=!selector && word(PARTY,0x10+0x14*i);
    if(rides || (flags&8u) || (flags&(1u<<16)) || handle!=r->inactive_handle){r->inactive_handle=handle;r->inactive_updates=0;return;}
    uint64_t part=field(actor,0x1f8);
    /* V396: not while a companion or a received Skell is still being created
       (the slot function also switches the slot's Skell), and only after the
       state has lasted 150 session updates beyond that. */
    for(unsigned k=1;k<XCX_PARTY_SLOTS;k++)if(received[k].object && !received[k].ready && !received[k].fault){r->inactive_updates=0;return;}
    if(!xcx_native_skell_slot_creation_settled(c,i)){r->inactive_updates=0;return;}   /* V432: this slot's Skell only (coop_native_skell.c) */
    if(!part || ++r->inactive_updates%150)return;
    if(!rt_dispatch_lookup(MAIN(0x1753ec)) || !rt_dispatch_lookup(MAIN(0x111d68)) || !rt_dispatch_lookup(MAIN(0xf94f8)) || !rt_dispatch_lookup(MAIN(0x1f8168)))return;
    uint8_t enabled=0;uint64_t part_object=field(part,0x20);if(part_object)(void)rd(part_object+0x20,&enabled,1);
    (void)call(c,MAIN(0x1753ec),2,i,1,0,0,0,0);
    (void)call(c,MAIN(0x111d68),3,i,1,0,0,0,0);
    uint32_t after_pair=0,after=0;(void)rd(actor+0xd0,&after_pair,4);
    if(!(after_pair&8u)) {
        uint64_t has_object=call(c,MAIN(0x1f8168),1,part,0,0,0,0,0);
        (void)call(c,MAIN(0xf94f8),3,actor,0,(has_object&1)?0:1,0,0,0);
    }
    (void)rd(actor+0xd0,&after,4);uint8_t enabled_after=0;if(part_object)(void)rd(part_object+0x20,&enabled_after,1);
    r->activations++;
    if(r->activations<=6 || !(r->activations%50))
        rt_log("native companions: guest: party slot %u: the copy %08x stood on foot without the active-body bit (flags %08x, selector %u, part object enabled %u); original pair 0x1753ec(%u,1), 0x111d68(%u,1,0): flags %08x%s; now flags %08x, part object enabled %u; call %u",
            i,handle,flags,(unsigned)selector,enabled,i,i,after_pair,(after_pair&8u)?"":"; the slot function skipped it, its own call 0xf94f8(actor,0,..) made",after,enabled_after,r->activations);
}
/* The host took the slot's member out of its party: its object reports state 2
   (host_member_gone). The receiving object's update of the original posts
   event 0x4a with the state as selector when the state changes, and selector
   2 retires the actor that holds the object (coop_native_presence.h). If the
   copy still holds the object a second later, that event is asked for here
   once, as the creation (selector 1) is asked for in the guest tick. The
   slot's reservation is kept for a member the host puts back. */
static void guest_gone(Cpu *c,Received *r,unsigned i,uint64_t interface,uint64_t now) {
    uint32_t handle=word(PARTY,0xc+0x14*i);uint64_t actor=resolve(handle);
    int holds=actor && field(actor,0x1c8)==r->object;
    if(!r->gone) {
        r->gone=1;r->gone_ms=now;r->retire_asked=0;r->ready=0;r->attempted=0;
        rt_log("native companions: guest: party slot %u: the host took its member out of the party (object %llx state 2); copy %08x %s",
            i,(unsigned long long)r->id,handle,holds?"stands, removal follows":"is not standing");
    }
    if(holds && !r->retire_asked && now-r->gone_ms>=1000 && rt_dispatch_lookup(MAIN(0x445f80))) {
        r->retire_asked=1;
        (void)call(c,MAIN(0x445f80),5,interface,0x4a,3,XCX_NATIVE_PRESENCE_GONE_STATE,r->object,0);
        rt_log("native companions: guest: party slot %u: copy %08x still holds the object a second later; the original event 0x4a selector 2 asked once",i,handle);
    }
    if(!holds && r->gone==1) {
        r->gone=2;
        rt_log("native companions: guest: party slot %u: the copy is removed (party handle %08x, record mode %u)%s",
            i,handle,slot_mode(i),r->retire_asked?" after the event asked here":" by the original");
    }
}
static int reserve_guest_slot(Received *r,Cpu *c,unsigned i,uint32_t master_handle,uint64_t now) {
    if(!r->begun) {
        if(now<r->next_ms)return 0;
        r->next_ms=now+500;
        unsigned accept=r->reservation.accept_network_record;
        memset(&r->reservation,0,sizeof r->reservation);r->reservation.accept_network_record=accept;r->reservation.index=i;
        int result=xcx_native_player_slot_begin(1,&r->reservation,c,master_handle,rd,resolve);
        if(result>=0){r->begun=1;
            rt_log("native companions: guest: party slot %u: reservation started (%s)",i,r->reservation.reason?r->reservation.reason:"pending");}
        else if(r->reservation.reason!=r->reason){r->reason=r->reservation.reason;
            rt_log("native companions: guest: party slot %u: reservation waiting: %s",i,r->reason?r->reason:"unknown");}
        return 0;
    }
    if(r->reservation.phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE) {
        int result=xcx_native_player_slot_poll(1,&r->reservation,c,rd,resolve);
        /* V345: a reservation that ends is begun again (the user's V344
           session lost both companions for good at the first refusal);
           the other player's slot is retried the same way (V208). */
        if(result<0){r->begun=0;r->next_ms=now+500;
            if(r->ended_reports<8){r->ended_reports++;rt_log("native companions: guest: party slot %u: reservation ended: %s; begun again in 500 ms",i,r->reservation.reason?r->reservation.reason:"unknown");}}
        return 0;
    }
    return r->reservation.phase==XCX_NATIVE_SLOT_RESERVED;
}
void xcx_native_companions_tick(Cpu *c,uint64_t controller,uint64_t interface,uint32_t master_handle,
                                int player_slot_reserved,unsigned remote_player_slot,int capacity_ok,unsigned world_rebinds,
                                int player_ready,int host_party_join) {
    if(!c || !controller || !interface || !enabled())return;
    if(atomic_flag_test_and_set_explicit(&guest_lock,memory_order_acquire))return;
    uint64_t now=plat_now_ms();
    movement_diag(c,"guest");skell_hp_watch("guest");skell_animation_changes(c,"guest");animation_array_watch("guest");request_list_watch("guest");
    for(unsigned i=1;i<XCX_PARTY_SLOTS;i++) {
        Received *r=&received[i];
        if(r->fault || i==remote_player_slot || (!r->object && !host_party_join))continue;
        if(r->object && (field(r->object,0)!=PLAYER_VTABLE || field(r->object,0x20)!=r->id)){r->fault=1;
            rt_log("native companions: guest: party slot %u: the received object changed identity; left alone",i);continue;}
        xcx_native_player_slot_claimed(host_party_join ? 0xeu : (1u<<remote_player_slot)|xcx_native_companions_slots());
        if(r->rebinds!=world_rebinds) {
            /* A world reset rebuilt the party: the slot is reserved again and
               the original creation is asked again, as for the other player. */
            r->rebinds=world_rebinds;
            if(r->begun){memset(&r->reservation,0,sizeof r->reservation);r->reservation.accept_network_record=1;}
            r->begun=0;r->attempted=0;r->ready=0;r->next_ms=0;
            rt_log("native companions: guest: party slot %u: world rebind %u; the slot is reserved and the companion created again",i,world_rebinds);
        }
        if (!r->object) {
            /* A guest follower has no authority even when the host leaves
               this slot empty. Keep the ordinary reservation for any host
               member that subsequently arrives. */
            if (player_slot_reserved && (r->begun || slot_mode(i) & 2u))
                (void)reserve_guest_slot(r,c,i,master_handle,now);
            continue;
        }
        {   /* V326, read-only: where a companion's slot stands, every 2 s while it is not ready. */
            static uint64_t diag_ms[XCX_PARTY_SLOTS];static unsigned diag_count;
            if(!r->ready && r->gone!=2 && now-diag_ms[i]>=2000 && diag_count<120){diag_ms[i]=now;diag_count++;
                uint16_t st=0;int8_t os=-1;uint32_t wp=9,ap=9;uint64_t q=field(MAIN(0x1fefcb0),0);
                (void)rd(r->object+0x64,&st,2);(void)rd(r->object+0x1d8,&os,1);(void)rd(field(controller,8)+0xc98,&wp,4);if(q)(void)rd(q+0x40,&ap,4);
                rt_log("native companions: guest: diag party slot %u: other player's slot reserved %d, begun %u phase %u (%s) attempted %u, object state %u slot %d, party handle %08x Skell %08x mode %u, capacity %d flow ready %d world pending %u actor queue pending %u",
                    i,player_slot_reserved,r->begun,(unsigned)r->reservation.phase,r->reservation.reason?r->reservation.reason:"-",r->attempted,(unsigned)st,(int)os,
                    word(PARTY,0xc+0x14*i),word(PARTY,0x10+0x14*i),slot_mode(i),capacity_ok,player_ready,wp,ap);}
        }
        {   /* V367 (user's V366 session native-manual-v366-companions-split-
               20261125-152733092-60880): when the host's object carries
               another member's character block, the original on this game
               rebuilds the copy by itself (party handles 00190001 ->
               00310004 -> 00410006 across two changes, no call of ours in
               between). V365 and V366 also retired the copy and reset the
               slot's reservation here; that did nothing for the change and
               lost the reservation's state, so after the next fast travel
               both companions were refused for good ("slot1 guard: backing
               state 4"). Removed; this only reports the change. */
            unsigned char now_id[sizeof r->identity];
            if(r->ready && rd(r->object+0x218,now_id,sizeof now_id) && now_id[0] && (!r->identity_known || memcmp(now_id,r->identity,sizeof now_id))) {
                char name[32]={0};memcpy(name,now_id,sizeof name-1);for(unsigned k=0;k<sizeof name-1 && name[k];k++)if(name[k]<32 || name[k]>126)name[k]='?';
                rt_log("native companions: guest: party slot %u: the host's object %llx %s %s; party handle %08x, record mode %u; read-only",
                    i,(unsigned long long)r->id,r->identity_known?"now carries another member's character block:":"carries the character block of",name,word(PARTY,0xc+0x14*i),slot_mode(i));
                memcpy(r->identity,now_id,sizeof now_id);r->identity_known=1;
            }
        }
        {
            uint16_t state=0;(void)rd(r->object+0x64,&state,2);
            if(!xcx_native_presence_shown(state)){guest_gone(c,r,i,interface,now);continue;}
            if(r->gone) {
                r->gone=0;r->back_ms=now;r->attempted=0;r->ready=0;
                rt_log("native companions: guest: party slot %u: the host put a member in the slot again (object %llx state %u); the copy is built again",
                    i,(unsigned long long)r->id,(unsigned)state);
            }
        }
        /* V328 (run native-auto-v327-20261125-084656: after a world reset the
           actor in one companion's slot already held the received object,
           flags bit 6 and holder pair set, and the reservation kept
           refusing it as "not this game's own companion"). An actor that
           holds the object is the companion; there is nothing to reserve
           or to ask for. */
        {
            uint32_t held_handle=word(PARTY,0xc+0x14*i);uint64_t held_actor=resolve(held_handle);
            if(held_actor && field(held_actor,0x1c8)==r->object) {
                if(!r->ready){r->ready=1;r->attempted=1;
                    rt_log("native companions: guest: party slot %u: actor %08x already holds the host's object %llx (record mode %u); companion ready",
                        i,held_handle,(unsigned long long)r->id,slot_mode(i));}
                activate_on_foot(c,r,i,held_handle,held_actor);
                continue;
            }
        }
        if(!player_slot_reserved)continue;   /* the other player's slot first */
        if(!reserve_guest_slot(r,c,i,master_handle,now))continue;
        uint16_t state=0;(void)rd(r->object+0x64,&state,2);
        /* V316: one creation at a time (coop_native_skell.c remote_update has
           the evidence: two creations in one tick were given the same heap
           group). A companion is asked for once the other game's player
           stands and no other companion is still being created. */
        /* V327 (V326 readout: "flow ready 0" in every line while the other
           player's actor stood): xcx_native_player_flow_ready() takes the
           flow's lock, which the flow holds while it calls this tick, so it
           always answered 0 here and no companion was ever asked for by this
           tick. The flow passes its own answer instead. */
        int creating=!player_ready;
        for(unsigned k=1;k<XCX_PARTY_SLOTS;k++)if(k!=i && received[k].object && received[k].attempted && !received[k].ready && !received[k].fault)creating=1;
        /* After a member is put back the original's own state event may build
           the copy (the actor check above then marks it ready): it is given
           1.5 s before the creation is asked for here. */
        if(r->back_ms && now-r->back_ms<1500)continue;
        if(!r->attempted && state==1 && capacity_ok && !creating) {
            uint32_t world_pending=1,actor_pending=1;uint64_t actor_queue=field(MAIN(0x1fefcb0),0);int8_t object_slot=-1;
            if(!rd(field(controller,8)+0xc98,&world_pending,4) || world_pending || !actor_queue ||
               !rd(actor_queue+0x40,&actor_pending,4) || actor_pending)continue;
            if(!rd(r->object+0x1d8,&object_slot,1) || object_slot!=(int8_t)i || word(PARTY,0xc+0x14*i))continue;
            r->attempted=1;
            (void)call(c,MAIN(0x445f80),5,interface,0x4a,3,1,r->object,0);
            rt_log("native companions: guest: party slot %u: original creation event 0x4a asked once for object %llx (state %u)",i,(unsigned long long)r->id,(unsigned)state);
        }
        if(r->attempted && !r->ready) {
            uint32_t handle=word(PARTY,0xc+0x14*i);uint64_t actor=resolve(handle);
            if(actor && field(actor,0x1c8)==r->object) {
                r->ready=1;float p[3]={0};(void)rd(actor+0x50,p,12);
                rt_log("native companions: guest: party slot %u: COMPANION ACTOR READY handle %08x actor %llx at %.1f %.1f %.1f, record mode %u; built by the original for the host's object %llx",
                    i,handle,(unsigned long long)actor,p[0],p[1],p[2],slot_mode(i),(unsigned long long)r->id);
            }
        }
    }
    atomic_flag_clear_explicit(&guest_lock,memory_order_release);
}
