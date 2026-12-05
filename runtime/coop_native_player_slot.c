#include "coop_native_player_slot.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdio.h>
#include <string.h>

#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
#define PARTY MAIN(0x1df58d0)
typedef struct Scratch { uint8_t appearance[0x748]; float position[3]; } Scratch;
typedef struct View {
    uint64_t world,characters,persistent,master;
    uint32_t handles[4],secondary[4];
    uint8_t backing[4][0x748],party[32],modes[4][3];
} View;
typedef struct GuardFailure {
    const char *invariant;
    int slot;
    unsigned offset,readable;
    uint64_t expected,actual;
} GuardFailure;
static int guard_failure(GuardFailure *f,const char *invariant,int slot,unsigned offset,
                         unsigned readable,uint64_t expected,uint64_t actual) {
    if (f) *f=(GuardFailure){invariant,slot,offset,readable,expected,actual};
    return 0;
}
static int ptr(uint64_t p) { return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x3000 && !(p&7); }
static int rd(XcxNativeSlotRead r,uint64_t p,void *v,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && r(p,v,n);
}
static int eq64(XcxNativeSlotRead r,uint64_t p,uint64_t want) {
    uint64_t v;return rd(r,p,&v,8) && v==want;
}
static int bounded_float(float f) { uint32_t b;memcpy(&b,&f,4);return (b&0x7fffffffu)<=0x49742400u; }
static int view_detail(XcxNativePlayerSlotState *s,XcxNativeSlotRead r,XcxNativeSlotResolve resolve,
                       View *v,GuardFailure *f) {
    memset(v,0,sizeof *v);uint8_t initialized,type,cleanup,riding_selector;uint32_t selected,world_handle,flags,own_skell;uint16_t slot;
    uint64_t word;
    /* Keep the original read/check order. Failure details use only values
       already read by that check; diagnostics never resample guest memory. */
#define READ(label,index,offset,address,output,size) \
    do { if (!rd(r,address,output,size)) return guard_failure(f,label,index,offset,0,0,0); } while (0)
#define REQUIRE(test,label,index,offset,want,got) \
    do { if (!(test)) return guard_failure(f,label,index,offset,1,want,got); } while (0)
#define EQUAL64(label,index,offset,address,want) \
    do { READ(label,index,offset,address,&word,8); REQUIRE(word==(want),label,index,offset,want,word); } while (0)
    READ("world initialized",-1,0x1df5950,MAIN(0x1df5950),&initialized,1);
    REQUIRE(initialized&1,"world initialized",-1,0x1df5950,1,initialized&1);
    READ("world pointer",-1,0x1df5960,MAIN(0x1df5960),&v->world,8);
    REQUIRE(ptr(v->world),"world pointer range",-1,0x1df5960,0,v->world);
    READ("characters pointer",-1,0x1f90530,MAIN(0x1f90530),&v->characters,8);
    REQUIRE(ptr(v->characters),"characters pointer range",-1,0x1f90530,0,v->characters);
    READ("persistent pointer",-1,0x1dc1408,MAIN(0x1dc1408),&v->persistent,8);
    REQUIRE(ptr(v->persistent),"persistent pointer range",-1,0x1dc1408,0,v->persistent);
    READ("world selected slot",-1,0x40,v->world+0x40,&selected,4);
    REQUIRE(!selected,"world selected slot",-1,0x40,0,selected);
    READ("world master handle",0,0x20,v->world+0x20,&world_handle,4);
    /* V220 (V219 manual: fast travel while riding; both games refused the
       rebind reservation here for 20 s). World +0x20+4*slot is the handle of
       the actor under that slot's control, not always the character: the
       world setup stores the character's handle on foot (0x1e2718) and the
       Skell's when the player rides (0x1e27cc, chosen at 0x123830), boarding
       and getting out keep it current (0x1e1fc4, 0x1e202c after 0x1753ec).
       The original names that actor from the party entry (0x174d14): the
       Skell handle +0x10 when the selector byte +0x16 is 0, else the
       character +0xc. The same rule here; any other value still refuses. */
    READ("party selector",0,0x16,PARTY+0x16,&riding_selector,1);
    READ("party secondary handle",0,0x10,PARTY+0x10,&own_skell,4);
    REQUIRE(world_handle==s->master_handle ||
            (!riding_selector && (own_skell&0x7ffff) && world_handle==own_skell),
            "world master handle",0,0x20,s->master_handle,world_handle);
    v->master=resolve(s->master_handle);
    REQUIRE(ptr(v->master),"master resolve",0,0,0,v->master);
    EQUAL64("master vtable",0,0,v->master,MAIN(0x1c33200));
    READ("master type",0,0xb4,v->master+0xb4,&type,1);
    REQUIRE(type==2,"master type",0,0xb4,2,type);
    READ("master character slot",0,0x28e,v->master+0x28e,&slot,2);
    REQUIRE(!slot,"master character slot",0,0x28e,0,slot);
    READ("master flags",0,0xd0,v->master+0xd0,&flags,4);
    REQUIRE(!(flags&((1u<<6)|(1u<<16))),"master flags mask10040",0,0xd0,0,flags);
    READ("master cleanup",0,0xd6,v->master+0xd6,&cleanup,1);
    REQUIRE(!(cleanup&6),"master cleanup mask6",0,0xd6,0,cleanup);
    for (unsigned i=0;i<4;i++) {
        uint64_t a=v->characters+0x28+0xb0*i,b=v->characters+0x2e8+0x18*i;
        uint64_t backing=v->characters+0x510+0x748*i;
        EQUAL64("primary vtable",i,0,a,MAIN(0x1c49248));
        EQUAL64("primary backing pointer",i,8,a+8,backing);
        EQUAL64("secondary vtable",i,0,b,MAIN(0x1c49650));
        EQUAL64("secondary backing pointer",i,8,b+8,backing+0x348);
        READ("primary mode",i,0x12,a+0x12,&v->modes[i][0],1);
        READ("secondary modes",i,0x12,b+0x12,&v->modes[i][1],2);
        READ("backing bytes",i,0,backing,v->backing[i],0x748);
        READ("party handle",i,0xc,PARTY+0xc+0x14*i,&v->handles[i],4);
        READ("party secondary handle",i,0x10,PARTY+0x10+0x14*i,&v->secondary[i],4);
    }
    REQUIRE(v->handles[0]==s->master_handle,"party master handle",0,0xc,s->master_handle,v->handles[0]);
    READ("persistent party bytes",-1,0x1b5dc,v->persistent+0x1b5dc,v->party,32);
    word=resolve(s->master_handle);
    REQUIRE(word==v->master,"master resolve coherence",0,0,v->master,word);
#undef READ
#undef REQUIRE
#undef EQUAL64
    return 1;
}
static int view(XcxNativePlayerSlotState *s,XcxNativeSlotRead r,XcxNativeSlotResolve resolve,View *v) {
    return view_detail(s,r,resolve,v,NULL);
}
/* V288: the party slot this reservation works on. A zero-initialized state
   means slot index 1, the companion slot every build up to V287 used. */
static unsigned slot_index(const XcxNativePlayerSlotState *s) { return s->index>=1 && s->index<=3 ? s->index : 1; }
#define K slot_index(s)
/* V325 (run native-auto-v324-20261125-082659: after a world reset the
   reservation of a companion's slot ended with "other records changed"
   because the other player's slot, which the remote player flow was
   reserving at the same time, had changed). The surroundings check below
   asserts that nothing but this reservation touches the party; with several
   reservations (the other player's slot and one per received companion) the
   slots the others hold change by design and are left out of it.
   The check no longer compares any other slot's record (surroundings_detail), so the mask is kept for the
   callers that set it and read by nothing. */
static _Atomic unsigned claimed_slots;
void xcx_native_player_slot_claimed(unsigned mask) { atomic_store(&claimed_slots,mask&0xeu); }
static int same_bytes(const uint8_t *a,const uint8_t *b,size_t n,GuardFailure *f,
                      const char *label,int slot,unsigned offset) {
    if (!memcmp(a,b,n)) return 1;
    for (size_t i=0;i<n;i++) if (a[i]!=b[i])
        return guard_failure(f,label,slot,offset+(unsigned)i,1,a[i],b[i]);
    return 0;
}
static int surroundings_detail(XcxNativePlayerSlotState *s,const View *v,GuardFailure *f) {
    if (s->world!=v->world) return guard_failure(f,"world pointer",-1,0x1df5960,1,s->world,v->world);
    if (s->characters!=v->characters) return guard_failure(f,"characters pointer",-1,0x1f90530,1,s->characters,v->characters);
    if (s->persistent!=v->persistent) return guard_failure(f,"persistent pointer",-1,0x1dc1408,1,s->persistent,v->persistent);
    if (s->master!=v->master) return guard_failure(f,"master pointer",0,0,1,s->master,v->master);
    if (!same_bytes(s->party,v->party,32,f,"persistent party bytes",-1,0x1b5dc)) return 0;
    /* The character records and mode bytes of the other party slots are not compared. Up to V465 they had to be
       byte for byte what they were at the reservation (slot 0 left out since V345, the slots of other
       reservations since V325). They are the game's while it plays: a fight changes a companion's record (run
       20261204-234652, host, End Online Co-op a few seconds after a battle: "backing bytes slot 2 offset 7c
       expected a6 actual a7"), the release was refused here, the remote player was quarantined and the host's
       close never finished. This reservation reads and writes its own slot only (K), so the others' bytes say
       nothing about it. The pointers above and the saved party list still have to be the reservation's. */
    /* V441. Until V440 this also required the slot's Skell handle (party +0x10) to be the one seen at the
       reservation. Since V218 the other player's Skell stands in that field while they have one
       (coop_native_skell.c attaches it and retires the displaced companion Skell), so at the end of every
       session with a Skell the release was refused here, the remote player was quarantined and the session
       never finished closing (run native-auto-v437-20261126-235322, both games: expected 80b80018 actual
       84880092). The field belongs to the Skell module during a session; it is no evidence about this
       reservation. */
    return 1;
}
static int surroundings(XcxNativePlayerSlotState *s,const View *v) {
    return surroundings_detail(s,v,NULL);
}
static void coherence_detail(const View *a,const View *b,GuardFailure *f) {
    /* Both Views are zero-initialized, so padding cannot be the first drift. */
    const uint8_t *x=(const uint8_t *)a,*y=(const uint8_t *)b;
    for (size_t i=0;i<sizeof *a;i++) if (x[i]!=y[i]) {
        const char *label="view header byte";int slot=-1;unsigned offset=(unsigned)i;
        if (i>=offsetof(View,backing) && i<offsetof(View,party)) {
            size_t n=i - offsetof(View,backing);label="backing bytes";slot=(int)(n/0x748);offset=(unsigned)(n%0x748);
        } else if (i>=offsetof(View,party) && i<offsetof(View,modes)) {
            label="persistent party bytes";offset=0x1b5dc+(unsigned)(i - offsetof(View,party));
        } else if (i>=offsetof(View,modes) && i<offsetof(View,modes)+sizeof a->modes) {
            size_t n=i - offsetof(View,modes);label="mode bytes (primary,secondary,status)";slot=(int)(n/3);offset=(unsigned)(n%3);
        } else if (i>=offsetof(View,handles) && i<offsetof(View,secondary)) {
            size_t n=i - offsetof(View,handles);label="party handle bytes";slot=(int)(n/4);offset=0xc+(unsigned)(n%4);
        } else if (i>=offsetof(View,secondary) && i<offsetof(View,backing)) {
            size_t n=i - offsetof(View,secondary);label="party secondary handle bytes";slot=(int)(n/4);offset=0x10+(unsigned)(n%4);
        } else {
            static const char *const labels[]={"world pointer bytes","characters pointer bytes","persistent pointer bytes","master pointer bytes"};
            if (i<32) { label=labels[i/8];offset=(unsigned)(i%8); }
        }
        guard_failure(f,label,slot,offset,1,x[i],y[i]);return;
    }
}
static int guarded_view(XcxNativePlayerSlotState *s,XcxNativeSlotRead r,XcxNativeSlotResolve resolve,View *v) {
    View again;GuardFailure failure={0};const char *stage="first view";
    if (!view_detail(s,r,resolve,v,&failure)) goto fail;
    stage="pinned surroundings";
    if (!surroundings_detail(s,v,&failure)) goto fail;
    stage="second view";
    if (!view_detail(s,r,resolve,&again,&failure)) goto fail;
    stage="double-read coherence";
    if (!memcmp(v,&again,sizeof *v)) return 1;
    coherence_detail(v,&again,&failure);
fail:
    if (!s->guard_reported) {
        s->guard_reported=1;
        rt_log("native player slot: guard refusal stage %s invariant %s slot %d offset %x readable %u expected %llx actual %llx phase %u closing %u",
            stage,failure.invariant?failure.invariant:"unknown",failure.slot,failure.offset,failure.readable,
            (unsigned long long)failure.expected,(unsigned long long)failure.actual,s->phase,s->closing);
    }
    return 0;
}
static int restored_backing(const uint8_t *saved,const uint8_t *actual) {
    /* Native343af4/343c58 use strcpy for the primary0x40/secondary0x20
       names, including during343d00 clear. Only bytes beyond a matching,
       bounded NUL are unspecified. Length words and every other byte remain
       strict; this exception is used only to verify restored slot1. */
    static const unsigned starts[]={0,0x348},sizes[]={0x40,0x20};
    for (unsigned i=0;i<2;i++) {
        const uint8_t *a=memchr(saved+starts[i],0,sizes[i]);
        const uint8_t *b=memchr(actual+starts[i],0,sizes[i]);
        if (!a || !b || a-(saved+starts[i])!=b-(actual+starts[i]) ||
            memcmp(saved+starts[i],actual+starts[i],(size_t)(a-saved-starts[i])+1)) return 0;
    }
    return !memcmp(saved+0x40,actual+0x40,0x348-0x40) &&
        !memcmp(saved+0x368,actual+0x368,0x748-0x368);
}
static int actor(unsigned want,XcxNativeSlotRead r,XcxNativeSlotResolve resolve,uint32_t handle,
                 uint64_t object,uint64_t control,uint64_t *out,uint32_t owned[2]) {
    uint64_t a=resolve(handle),pair[2],sentinel,links[2];uint32_t self,flags,children[17];
    uint16_t slot;uint8_t type,cleanup;
    if (!(handle&0x7ffff) || !ptr(a) || !eq64(r,a,MAIN(0x1c33200)) ||
        !rd(r,a+0x130,&self,4) || self!=handle || !rd(r,a+0xb4,&type,1) || type!=2 ||
        /* Retirement 0x1ef7e0 does not select on party member kind.
           The 0x0c scan belongs to the later native respawn 0x126c48. */
        !rd(r,a+0x28e,&slot,2) || slot!=want ||
        !rd(r,a+0xd0,&flags,4) || (flags&(1u<<16)) ||
        !!(flags&(1u<<6))!=!!object || !rd(r,a+0xd6,&cleanup,1) || (cleanup&6) ||
        !rd(r,a+0x1c8,pair,16) || pair[0]!=object || pair[1]!=control ||
        !rd(r,a+0x148,&sentinel,8) || !ptr(sentinel) || !rd(r,sentinel,links,16) ||
        /* 0x1ef7e0 first calls 0x1ef750, which traverses this list until
           its sentinel and resolves each live attachment for retirement. */
        !ptr(links[0]) || !ptr(links[1]) || !rd(r,a+0x180,children,sizeof children)) return 0;
    if (owned) owned[0]=owned[1]=0;
    for (unsigned i=0;i<17;i++) if (children[i]&0x8007ffffu) {
        /* Native1ef7e0 retires +180..1bc and +1c0, clearing each child's+134.
           The supported live shape is at most two owned, childless type7
           equipment actors. No linked descendants or other actor types. */
        uint64_t child=resolve(children[i]),end,ends[2],holder[2];uint32_t ch,parent,nested[17],cf;uint8_t ct,cc;
        if (i>=2 || !ptr(child) || child==a || !eq64(r,child,MAIN(0x1c33200)) ||
            !rd(r,child+0xb4,&ct,1) || ct!=7 || !rd(r,child+0x130,&ch,4) || ch!=children[i] ||
            !rd(r,child+0x134,&parent,4) || parent!=handle ||
            !rd(r,child+0xd0,&cf,4) || (cf&((1u<<6)|(1u<<16))) ||
            !rd(r,child+0xd6,&cc,1) || (cc&6) || !rd(r,child+0x1c8,holder,16) || holder[0] || holder[1] ||
            /* V327 (V326 readout after the host's fast travel: the actor the
               original had rebuilt in a companion's slot was refused here
               for good because its first weapon actor's list +0x148 was
               not empty, flags f, while everything else matched). The
               retirement is the original's own 0x1ef7e0, which the
               original also uses for a member whose weapon is in use; the
               child's list is no longer required to be empty, only
               readable. */
            !rd(r,child+0x148,&end,8) || !ptr(end) || !rd(r,end,ends,16) ||
            !rd(r,child+0x180,nested,sizeof nested) || resolve(children[i])!=child) return 0;
        for (unsigned j=0;j<17;j++) if (nested[j]&0x8007ffffu) return 0;
        if (i && children[0]==children[1]) return 0;
        if (owned) owned[i]=children[i];
    }
    if (object) {
        uint8_t role;int8_t physical;int64_t strong;
        if (!ptr(object) || !ptr(control) || !eq64(r,object,MAIN(0x1c55b88)) ||
            !rd(r,object+0x30,&role,1) || role || !rd(r,object+0x1d8,&physical,1) || physical!=(int)want ||
            !rd(r,control+8,&strong,8) || strong<0) return 0;
    }
    if (resolve(handle)!=a) return 0;*out=a;return 1;
}
static int queue(XcxNativeSlotRead r,uint64_t *q,uint32_t *count,uint32_t *head) {
    uint8_t mutex,bytes[0x68];
    if (!rd(r,MAIN(0x1fefcb0),q,8) || !ptr(*q) || !rd(r,*q+0x38,&mutex,1) || mutex>1 ||
        !rd(r,*q+0x40,count,4) || *count>254 || !rd(r,*q+0x44,head,4) || *head>255) return 0;
    for (unsigned i=0;i<2;i++) if (!rd(r,*q+0x50+0x68*((*count+*head+i)&255),bytes,sizeof bytes)) return 0;
    return 1;
}
static int ordinary_party(XcxNativeSlotRead r,XcxNativeSlotResolve resolve,const View *v) {
    /* Original c96d0(1,0x7fb4): type1 selects the first bitfield. When this
       predicate is true, 126c48 (the ordinary companion respawn callback that
       12be18 queues) also scans the party for a kind 0x0c actor and places it.
       V207 (V206 manual on the Skell save: both games refused here; the flag
       is set later in the story): that scan is the original respawn's own
       behaviour, so the flag no longer refuses the slot. The flag word is
       still read coherently (stable manager/array/bitfield pointers). */
    uint64_t manager,array,bits,again;uint32_t word,word2;
    if (!rd(r,MAIN(0x1f94df8),&manager,8)) return 0;
    if (manager) {
        if (!ptr(manager) || !rd(r,manager+8,&array,8) || !ptr(array) ||
            !rd(r,array,&bits,8) || !ptr(bits) || !rd(r,bits+0xff4,&word,4) ||
            !rd(r,manager+8,&again,8) || again!=array || !rd(r,array,&again,8) || again!=bits ||
            !rd(r,bits+0xff4,&word2,4) || word!=word2) return 0;
    }
    if (!rd(r,MAIN(0x1f94df8),&again,8) || again!=manager) return 0;
    for (unsigned i=0;i<4;i++) if (v->handles[i]&0x7ffff) {
        uint64_t a=resolve(v->handles[i]);uint16_t kind;
        if (!a || !rd(r,a+0x28c,&kind,2) || resolve(v->handles[i])!=a) return 0;
    }
    return 1;
}
static uint64_t call(Cpu *c,uint64_t fn,unsigned n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,float yaw) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    if (fn==MAIN(0x12be18)) { float degrees=yaw*57.29577951308232f;uint32_t bits;memcpy(&bits,&degrees,4);c->v[0]=bits; }
    uint64_t result=rt_call(c,fn,(int)n,a,b,d,e);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
static int functions(void) {
    static const uint64_t entries[]={MAIN(0x1ef7e0),MAIN(0x34c4f0),MAIN(0x34c380),MAIN(0x34c4c0),
        MAIN(0x346d84),MAIN(0x346dc0),MAIN(0x12be18)};
    for (unsigned i=0;i<sizeof entries/sizeof entries[0];i++) if (!rt_dispatch_lookup(entries[i])) return 0;
    return 1;
}
static int enter(XcxNativePlayerSlotState *s,Cpu *c,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    if (!s || !c || !r || !resolve || !c->thread || !c->tpidr) return 0;
    unsigned zero=0;if (!atomic_compare_exchange_strong(&s->busy,&zero,1)) { atomic_store(&s->contended,1);return 0; }
    if (atomic_load(&s->contended) || (s->owner_thread &&
        (s->owner_thread!=plat_thread_id() || s->guest_tls!=c->tpidr))) {
        s->reason="slot owner/contended";atomic_store(&s->busy,0);return 0;
    }
    return 1;
}
static int uncertain(XcxNativePlayerSlotState *s,const char *why) { s->phase=XCX_NATIVE_SLOT_UNCERTAIN;s->reason=why;return -2; }
static int refused(XcxNativePlayerSlotState *s,const char *why) { s->reason=why;return -1; }
static int restore_stage(XcxNativePlayerSlotState *s,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    View v;return !atomic_load(&s->contended) && view(s,r,resolve,&v) && surroundings(s,&v) && !v.handles[K];
}
static int step(XcxNativePlayerSlotState *s,Cpu *c,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    View v;
    if (s->phase==XCX_NATIVE_SLOT_UNCERTAIN || atomic_load(&s->contended)) return uncertain(s,"slot uncertain/contended");
    if (!guarded_view(s,r,resolve,&v))
        return refused(s,"slot world/master/other records changed");
    if (s->phase==XCX_NATIVE_SLOT_RESTORED) return 1;
    if (s->phase==XCX_NATIVE_SLOT_RESPAWN_PENDING) {
        uint64_t a;
        if (!v.handles[K]) return 0;
        if (v.handles[K]==s->old_handle || v.handles[K]==s->remote_handle ||
            !actor(K,r,resolve,v.handles[K],0,0,&a,NULL) || !restored_backing(s->backing[K],v.backing[K]) ||
            memcmp(v.modes[K],s->modes[K],3)) return refused(s,"slot restored actor not confirmed");
        s->restored_handle=v.handles[K];s->phase=XCX_NATIVE_SLOT_RESTORED;s->reason="offline companion restored";
        if (s->scratch) { mem_kernel_free((void *)(uintptr_t)s->scratch,sizeof(Scratch));s->scratch=0; }
        return 1;
    }
    uint32_t retiring=s->phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE?s->old_handle:s->remote_handle;
    if (s->phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE || s->phase==XCX_NATIVE_SLOT_RETIRING_REMOTE) {
        if (resolve(retiring) || v.handles[K]) return 0;
        const uint32_t *children=s->phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE?s->old_children:s->remote_children;
        for (unsigned i=0;i<2;i++) if (children[i] && resolve(children[i])) return 0;
        if (!s->closing) {
            if (memcmp(v.backing[K],s->backing[K],0x748) || memcmp(v.modes[K],s->modes[K],3))
                return refused(s,"offline slot changed before clear");
            s->phase=XCX_NATIVE_SLOT_UNCERTAIN;
            call(c,MAIN(0x34c4f0),2,K,0,0,0,0);
            if (!view(s,r,resolve,&v) || !surroundings(s,&v) || v.handles[K] ||
                v.backing[K][0x78] || v.modes[K][0] || v.modes[K][1] || atomic_load(&s->contended))
                return uncertain(s,"native slot clear readback");
            s->phase=XCX_NATIVE_SLOT_RESERVED;s->reason="companion slot reserved";return 1;
        }
    } else if (s->phase!=XCX_NATIVE_SLOT_RESERVED) return refused(s,"slot phase");
    if (!s->closing) return 1;
    if (v.handles[K]) return refused(s,"unretired slot actor");
    if (s->empty) {
        /* V288. The slot held nobody before the session: there is no companion
           to respawn. The record the remote creation wrote (0x34c380, mode
           0x20) is cleared by the original 0x34c4f0(slot,0), the same call
           that empties a companion's slot before a reservation. */
        if (v.modes[K][0] || v.backing[K][0x78]) {
            s->phase=XCX_NATIVE_SLOT_UNCERTAIN;
            call(c,MAIN(0x34c4f0),2,K,0,0,0,0);
            if (!view(s,r,resolve,&v) || !surroundings(s,&v) || v.handles[K] ||
                v.backing[K][0x78] || v.modes[K][0] || atomic_load(&s->contended))
                return uncertain(s,"native empty slot clear readback");
        }
        s->restored_handle=0;s->phase=XCX_NATIVE_SLOT_RESTORED;s->reason="empty slot left empty";
        if (s->scratch) { mem_kernel_free((void *)(uintptr_t)s->scratch,sizeof(Scratch));s->scratch=0; }
        return 1;
    }
    uint64_t q,q2;uint32_t count,head,count2,head2;
    if (!ordinary_party(r,resolve,&v) || !queue(r,&q,&count,&head) || !queue(r,&q2,&count2,&head2) ||
        q!=q2 || count!=count2 || head!=head2) return refused(s,"respawn queue/type0c guard");
    Scratch *scratch=(Scratch *)(uintptr_t)s->scratch;
    if (!scratch) return uncertain(s,"slot scratch missing");
    memcpy(scratch->appearance,s->backing[K],0x748);memcpy(scratch->position,s->position,12);
    s->phase=XCX_NATIVE_SLOT_UNCERTAIN;
    call(c,MAIN(0x34c380),3,K,s->modes[K][0],s->scratch,0,0);
    if (!restore_stage(s,r,resolve)) return uncertain(s,"appearance restore interrupted");
    call(c,MAIN(0x34c4c0),2,K,s->scratch+0x348,0,0,0);
    if (!restore_stage(s,r,resolve)) return uncertain(s,"secondary restore interrupted");
    call(c,MAIN(0x346d84),2,s->characters+0x2e8+0x18*K,s->modes[K][1],0,0,0);
    if (!restore_stage(s,r,resolve)) return uncertain(s,"secondary mode restore interrupted");
    call(c,MAIN(0x346dc0),2,s->characters+0x2e8+0x18*K,s->modes[K][2],0,0,0);
    int view_ok=view(s,r,resolve,&v),other_ok=view_ok && surroundings(s,&v);
    int backing_ok=view_ok && restored_backing(s->backing[K],v.backing[K]);
    int modes_ok=view_ok && !memcmp(v.modes[K],s->modes[K],3);
    q2=0;count2=head2=0;
    int queue_ok=queue(r,&q2,&count2,&head2);
    unsigned contended=atomic_load(&s->contended);
    if (!view_ok || !other_ok || v.handles[K] || !backing_ok || !modes_ok ||
        !queue_ok || q!=q2 || count!=count2 || head!=head2 || contended) {
        unsigned offset=0x748;
        if (view_ok) for (unsigned i=0;i<0x748;i++) if (v.backing[K][i]!=s->backing[K][i]) { offset=i;break; }
        rt_log("native player slot: restore readback view %d others %d handle %x backing %d modes %d first-diff %x expected %u actual %u; modes expected %u,%u,%u actual %u,%u,%u; queue %d expected %llx/%u/%u actual %llx/%u/%u contention %u",
            view_ok,other_ok,view_ok?v.handles[K]:UINT32_MAX,backing_ok,modes_ok,offset,
            offset<0x748?s->backing[K][offset]:0,offset<0x748?v.backing[K][offset]:0,
            s->modes[K][0],s->modes[K][1],s->modes[K][2],
            view_ok?v.modes[K][0]:0,view_ok?v.modes[K][1]:0,view_ok?v.modes[K][2]:0,
            queue_ok,(unsigned long long)q,count,head,(unsigned long long)q2,count2,head2,contended);
        return uncertain(s,"native appearance restore readback");
    }
    call(c,MAIN(0x12be18),4,K,s->scratch+offsetof(Scratch,position),0,0,s->yaw);
    uint32_t after,after_head;uint64_t q3,callback;uint8_t slot;uint16_t focus;
    if (!rd(r,MAIN(0x1fefcb0),&q3,8) || q3!=q || !rd(r,q+0x40,&after,4) || after!=count+2 ||
        !rd(r,q+0x44,&after_head,4) || after_head!=head ||
        !rd(r,q+0x58+0x68*((count+head)&255),&callback,8) || callback!=MAIN(0x123890) ||
        !rd(r,q+0x58+0x68*((count+head+1)&255),&callback,8) || callback!=MAIN(0x126c48) ||
        !rd(r,q+0x98+0x68*((count+head)&255),&slot,1) || slot!=K ||
        !rd(r,q+0x92+0x68*((count+head)&255),&focus,2) || focus ||
        atomic_load(&s->contended)) return uncertain(s,"native respawn queue readback");
    s->phase=XCX_NATIVE_SLOT_RESPAWN_PENDING;s->reason="ordinary companion respawn queued";return 0;
}
int xcx_native_player_slot_begin(int enabled,XcxNativePlayerSlotState *s,Cpu *c,
    uint32_t master_handle,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    if (!enabled) return 0;if (!enter(s,c,r,resolve)) return -1;
    int result=-1,empty=0;View v,again;uint64_t old=0;GuardFailure view_failure={0};
    if (s->phase!=XCX_NATIVE_SLOT_UNUSED) { result=refused(s,"slot attempt consumed");goto done; }
    s->phase=XCX_NATIVE_SLOT_REFUSED;s->master_handle=master_handle;
    /* Same conditions as before, each named so a refused reservation (V137
       world rebind) identifies the part of the guard that failed. */
    const char *term=!functions()?"slot1 guard: native functions":
        !view_detail(s,r,resolve,&v,&view_failure)?"slot1 guard: view":
        /* V288: a slot with no member (no actor, mode 0, backing state 0, no
           Skell) is reserved as it is; the terms that describe the companion
           to retire do not apply to it. */
        ((empty=!v.handles[K] && !v.modes[K][0] && !v.backing[K][0x78] && !v.secondary[K]),0)?"":
        /* V206 (V204 manual on the Skell save: refused here, the companion
           in slot1 has a Skell): the Skell handle is kept unchanged. */
        (v.secondary[K] && !(v.secondary[K]&0x7ffff))?"slot1 guard: secondary record":
        (!empty && !v.modes[K][0])?"slot1 guard: mode":
        (!empty && !v.backing[K][0x78])?"slot1 guard: backing state zero":
        (v.backing[K][0x78]==4 && !s->accept_network_record)?"slot1 guard: backing state 4":
        !memchr(v.backing[K],0,0x40)?"slot1 guard: primary name":
        !memchr(v.backing[K]+0x348,0,0x20)?"slot1 guard: secondary name":
        !ordinary_party(r,resolve,&v)?"slot1 guard: ordinary party":
        (!empty && !actor(K,r,resolve,v.handles[K],0,0,&old,s->old_children))?"slot1 guard: offline actor":
        (!view(s,r,resolve,&again) || memcmp(&v,&again,sizeof v))?"slot1 guard: view changed":NULL;
    if (term && !strcmp(term,"slot1 guard: offline actor")) {
        /* V207 diagnostic: the companion actor's checked fields (actor()). */
        uint64_t a=resolve(v.handles[K]),vt=0,pair[2]={0,0};uint32_t self=0,flags=0,children[17]={0};uint16_t slot=0,kind=0;uint8_t type=0,cleanup=0;
        if (ptr(a)) { (void)rd(r,a,&vt,8);(void)rd(r,a+0x130,&self,4);(void)rd(r,a+0xb4,&type,1);(void)rd(r,a+0x28e,&slot,2);
            (void)rd(r,a+0x28c,&kind,2);(void)rd(r,a+0xd0,&flags,4);(void)rd(r,a+0xd6,&cleanup,1);(void)rd(r,a+0x1c8,pair,16);
            (void)rd(r,a+0x180,children,sizeof children); }
        char list[17*96+1];size_t n=0;list[0]=0;
        for (unsigned i=0;i<17;i++) if (children[i]&0x8007ffffu) {
            uint64_t ch=resolve(children[i]);uint8_t ct=0;uint32_t parent=0;
            if (ptr(ch)) { (void)rd(r,ch+0xb4,&ct,1);(void)rd(r,ch+0x134,&parent,4); }
            uint32_t cf=0;uint8_t cc=0;uint64_t ch_holder[2]={0,0},ce=0,cl[2]={0,0};uint32_t cn[17]={0};unsigned nested=0;
            if (ptr(ch)) { (void)rd(r,ch+0xd0,&cf,4);(void)rd(r,ch+0xd6,&cc,1);(void)rd(r,ch+0x1c8,ch_holder,16);(void)rd(r,ch+0x148,&ce,8);
                if (ptr(ce)) (void)rd(r,ce,cl,16);(void)rd(r,ch+0x180,cn,sizeof cn);for (unsigned k=0;k<17;k++) if (cn[k]&0x8007ffffu) nested++; }
            n+=(size_t)snprintf(list+n,sizeof list-n,"%u:%x/t%u(parent %x flags %x cleanup %x holder %d list %d nested %u) ",i,children[i],ct,parent,cf,cc,
                ch_holder[0]||ch_holder[1],!(cl[0]==ce && cl[1]==ce),nested);
            if (n>=sizeof list) break;
        }
        uint64_t sentinel=0,links[2]={0,0};if (ptr(a)) { (void)rd(r,a+0x148,&sentinel,8);if (ptr(sentinel)) (void)rd(r,sentinel,links,16); }
        rt_log("native player slot: offline actor refused: handle %x actor %llx vt %llx self %x type %u slot %u (wanted %u) kind %x flags %x cleanup %x holder %llx/%llx list head %llx links %llx/%llx children %s",
            v.handles[K],(unsigned long long)a,(unsigned long long)vt,self,type,slot,K,kind,flags,cleanup,
            (unsigned long long)pair[0],(unsigned long long)pair[1],(unsigned long long)sentinel,(unsigned long long)links[0],(unsigned long long)links[1],list);
    }
    /* V220 diagnostic (V219 manual: "slot1 guard: view" did not say which of
       its checks refused). The values the failed check already read; logged
       when the refusing check changes (the caller retries the reservation),
       and again after a reservation whose view passed. */
    static const char *reported;static unsigned reports;
    if (!term || strcmp(term,"slot1 guard: view")) reported=NULL;
    else {
        if (view_failure.invariant!=reported && reports<64) {
            reported=view_failure.invariant;reports++;
            rt_log("native player slot: reservation view refused: invariant %s slot %d offset %x readable %u expected %llx actual %llx; read-only check, no change made",
                view_failure.invariant?view_failure.invariant:"unknown",view_failure.slot,view_failure.offset,view_failure.readable,
                (unsigned long long)view_failure.expected,(unsigned long long)view_failure.actual);
        }
    }
    if (term) { result=refused(s,term);goto done; }
    if (!empty && (!rd(r,old+0x50,s->position,12) || !rd(r,old+0x64,&s->yaw,4) ||
        !bounded_float(s->position[0]) || !bounded_float(s->position[1]) || !bounded_float(s->position[2]) || !bounded_float(s->yaw))) {
        result=refused(s,"companion transform");goto done;
    }
    Scratch *scratch=mem_kernel_alloc(sizeof *scratch,16);
    if (!scratch) { result=refused(s,"slot scratch allocation");goto done; }
    s->scratch=(uint64_t)(uintptr_t)scratch;s->owner_thread=plat_thread_id();s->guest_tls=c->tpidr;
    s->world=v.world;s->characters=v.characters;s->persistent=v.persistent;s->master=v.master;
    s->old_handle=v.handles[K];s->old_actor=old;s->secondary_handle=v.secondary[K];
    if (v.secondary[K]) {
        uint64_t doll=resolve(v.secondary[K]),vt=0;uint32_t self=0,flags=0;uint16_t slot=0,kind=0;uint8_t type=0;
        if (ptr(doll)) { (void)rd(r,doll,&vt,8);(void)rd(r,doll+0x130,&self,4);(void)rd(r,doll+0xb4,&type,1);
            (void)rd(r,doll+0x28e,&slot,2);(void)rd(r,doll+0x28c,&kind,2);(void)rd(r,doll+0xd0,&flags,4); }
        rt_log("native player slot: slot1 companion %x has Skell handle %x actor %llx vt %llx self %x type %u slot %u kind %x flags %x; kept unchanged",
            v.handles[K],v.secondary[K],(unsigned long long)doll,(unsigned long long)vt,self,type,slot,kind,flags);
    }
    memcpy(s->backing,v.backing,sizeof s->backing);memcpy(s->party,v.party,32);memcpy(s->modes,v.modes,sizeof s->modes);
    if (empty) {
        s->empty=1;s->old_handle=0;s->old_actor=0;s->phase=XCX_NATIVE_SLOT_RESERVED;
        s->reason="empty party slot reserved";result=1;
        rt_log("native player slot: party slot index %u holds nobody; reserved without retiring anyone",K);
        goto done;
    }
    s->phase=XCX_NATIVE_SLOT_UNCERTAIN;call(c,MAIN(0x1ef7e0),1,old,0,0,0,0);
    if (atomic_load(&s->contended)) { result=uncertain(s,"slot retirement contention");goto done; }
    s->phase=XCX_NATIVE_SLOT_RETIRING_OFFLINE;s->reason="offline companion retirement requested";result=0;
done: atomic_store(&s->busy,0);return result;
}
int xcx_native_player_slot_poll(int enabled,XcxNativePlayerSlotState *s,Cpu *c,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    if (!enabled) return 0;if (!enter(s,c,r,resolve)) return -1;
    int result=step(s,c,r,resolve);atomic_store(&s->busy,0);return result;
}
int xcx_native_player_slot_release(int enabled,XcxNativePlayerSlotState *s,Cpu *c,
    uint32_t handle,uint64_t object,uint64_t control,XcxNativeSlotRead r,XcxNativeSlotResolve resolve) {
    if (!enabled) return 0;if (!enter(s,c,r,resolve)) return -1;
    int result=-1;View v;uint64_t a;
    if (s->closing) { result=step(s,c,r,resolve);goto done; }
    if ((s->phase!=XCX_NATIVE_SLOT_RESERVED && s->phase!=XCX_NATIVE_SLOT_RETIRING_OFFLINE) ||
        !guarded_view(s,r,resolve,&v)) {
        result=refused(s,"slot release phase/world");goto done;
    }
    if (s->phase==XCX_NATIVE_SLOT_RETIRING_OFFLINE) {
        if (handle || object || control) { result=refused(s,"remote supplied before reservation");goto done; }
        s->closing=1;result=step(s,c,r,resolve);goto done;
    }
    if (!handle && !object && !control && !v.handles[K]) { s->closing=1;result=step(s,c,r,resolve);goto done; }
    if (!object || !control || v.handles[K]!=handle || !actor(K,r,resolve,handle,object,control,&a,s->remote_children)) {
        result=refused(s,"exact remote holder retirement guard");goto done;
    }
    s->remote_handle=handle;s->remote_actor=a;s->remote_object=object;s->remote_control=control;s->closing=1;
    s->phase=XCX_NATIVE_SLOT_UNCERTAIN;call(c,MAIN(0x1ef7e0),1,a,0,0,0,0);
    if (atomic_load(&s->contended)) { result=uncertain(s,"remote retirement contention");goto done; }
    s->phase=XCX_NATIVE_SLOT_RETIRING_REMOTE;s->reason="remote player retirement requested";result=0;
done: atomic_store(&s->busy,0);return result;
}
