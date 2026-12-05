#include "coop_native_quest_placement.h"
#include "coop_native_enemy_receive.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static uint64_t call(Cpu *c,uint64_t fn,int n,uint64_t a,uint64_t b,uint64_t d) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    uint64_t result=rt_call(c,fn,n,a,b,d,0,0);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
/* The fields of a spawner that are read here (see the header and section 5m
   of the investigation document): row +0x44, bank +0x4c, pop entries +0xe0,
   nodes waiting in its queue +0x1cc, living enemies +0x214, flag word +0x2a8,
   state +0x2ac. (+0x168 is the size of the queue as built and stays after the
   pop: V275 run, "live 1 queued 1" on a spawner whose enemy stood there.) */
typedef struct Spawner {uint32_t row,bank,live,queued;uint64_t entries;uint16_t flags;uint8_t state;} Spawner;
static int spawner_read(uint64_t p,Spawner *s) {
    memset(s,0,sizeof *s);
    return p>=0x10000 && !(p&7) && rd(p+0x44,&s->row,4) && rd(p+0x4c,&s->bank,4) && rd(p+0xe0,&s->entries,8) &&
        rd(p+0x1cc,&s->queued,4) && rd(p+0x214,&s->live,4) && rd(p+0x2a8,&s->flags,2) && rd(p+0x2ac,&s->state,1);
}
/* The host's spawner of a bank and row. The enemy placement manager
   (*(*(0x1d55668))+0x88, as 0x3831fc reads it) holds all its spawners in two
   containers (+8 and +0x10), which the original reads through their methods
   "count" (vtable +0x20) and "item i" (+0x40), as its own passes 0x36740c and
   0x37e730 do. The list at +0xb8 that V275 walked holds only the spawners
   whose condition passes (V275 run: 44 walked, the guest's boss not among
   them). */
static uint64_t spawner_find(Cpu *c,unsigned bank,unsigned row,unsigned *walked) {
    uint64_t p=0,holder=0,manager=0;
    *walked=0;
    if(!rd(MAIN(0x1d55668),&p,8) || !rd(p,&holder,8) || !rd(holder+0x88,&manager,8) || manager<0x10000 || (manager&7))return 0;
    for(unsigned k=0;k<2;k++) {
        uint64_t container=0,vtable=0,count_fn=0,item_fn=0;
        if(!rd(manager+8+8u*k,&container,8) || container<0x10000 || (container&7) || !rd(container,&vtable,8) ||
           !rd(vtable+0x20,&count_fn,8) || !rd(vtable+0x40,&item_fn,8) || !rt_dispatch_lookup(count_fn) || !rt_dispatch_lookup(item_fn))continue;
        uint32_t count=(uint32_t)call(c,count_fn,1,container,0,0);
        for(uint32_t i=0;i<count && i<XCX_PLACEMENT_SPAWNER_WALK;i++) {
            uint64_t object=call(c,item_fn,2,container,i,0);Spawner s;
            (*walked)++;
            if(spawner_read(object,&s) && s.bank==bank && s.row==row && s.entries)return object;
        }
    }
    return 0;
}

static uint64_t updating;                      /* the spawner whose update 0x383e40 is running */
/* The guest's requests, one slot per spawner (V460; bank and row before). All slots are
   sent together: with one slot a later request of another placement replaced
   the boss's before the host had seen it (V276 run, requests 3 and 4, 16 log
   lines apart). */
typedef struct GuestRequest {int open;XcxPlacementRequest request;uint64_t spawner;unsigned reasked;} GuestRequest;
static GuestRequest guests[XCX_PLACEMENT_REQUESTS];static uint16_t guest_serial;
static unsigned lines;
static uint64_t followed;static unsigned follow_ticks,follow_lines,follow_updates;
void xcx_native_quest_placement_update(uint64_t spawner){updating=spawner;if(spawner==followed && followed)follow_updates++;}
int xcx_native_quest_placement_requested(unsigned bank,unsigned row) {
    Spawner s;
    return spawner_read(updating,&s) && s.bank==bank && s.row==row && (s.flags&1u);
}
void xcx_native_quest_placement_turned_away(unsigned bank,unsigned row,unsigned data,const float xyz[3]) {
    if(!xyz || !data || bank>UINT16_MAX || row>UINT16_MAX || data>UINT16_MAX)return;
    Spawner s;uint64_t spawner=spawner_read(updating,&s) && s.bank==bank && s.row==row?updating:0;
    int used[XCX_PLACEMENT_REQUESTS],open[XCX_PLACEMENT_REQUESTS],same[XCX_PLACEMENT_REQUESTS];uint16_t serials[XCX_PLACEMENT_REQUESTS];
    for(unsigned i=0;i<XCX_PLACEMENT_REQUESTS;i++) {
        used[i]=guests[i].request.serial!=0;open[i]=guests[i].open;serials[i]=guests[i].request.serial;
        /* V460: one slot per spawner. Two spawners of one bank and row are two enemies of one encounter
           (the prologue's West Gate pack: pop ids 3 and 4, both bank 2 row 2, data 349); keyed by bank and
           row the later request replaced the earlier one and its spawner was never asked again. */
        same[i]=used[i] && xcx_native_placement_same(guests[i].request.bank,guests[i].request.row,guests[i].spawner,bank,row,spawner);
    }
    GuestRequest *g=&guests[xcx_native_placement_slot(used,open,same,serials,guest_serial)];
    guest_serial=xcx_native_placement_next_serial(guest_serial);
    g->request.serial=guest_serial;
    g->request.bank=(uint16_t)bank;g->request.row=(uint16_t)row;g->request.data=(uint16_t)data;
    memcpy(g->request.xyz,xyz,12);
    g->open=1;g->spawner=spawner;g->reasked=0;
    if(lines<64){lines++;
        rt_log("native quest placement: guest request %u (slot %u) for the host: bank %u row %u data %u at %.1f %.1f %.1f; own spawner %llx (state %u flags %04x live %u queued %u)",
            g->request.serial,(unsigned)(g-guests),bank,row,data,xyz[0],xyz[1],xyz[2],(unsigned long long)spawner,s.state,s.flags,s.live,s.queued);}
}
void xcx_native_quest_placement_answered(unsigned bank,unsigned row,unsigned data) {
    for(GuestRequest *g=guests;g<guests+XCX_PLACEMENT_REQUESTS;g++) {
        if(!g->open || g->request.bank!=bank || g->request.row!=row || g->request.data!=data)continue;
        /* V460: the answer is for the spawner whose update asked; another spawner of the same bank and
           row keeps its open request */
        if(!xcx_native_placement_same(g->request.bank,g->request.row,g->spawner,bank,row,updating))continue;
        g->open=0;
        if(lines<64){lines++;
            rt_log("native quest placement: guest request %u answered with the host's enemy; the guest's own spawner tracks it (asked again %u time(s))",
                g->request.serial,g->reasked);}
    }
}
static void guest_tick(Cpu *c,XcxNativeSessionTransport *t) {
    if(!guest_serial)return;
    unsigned char bytes[XCX_PLACEMENT_REQUESTS*XCX_PLACEMENT_REQUEST_BYTES];
    for(unsigned i=0;i<XCX_PLACEMENT_REQUESTS;i++)xcx_native_placement_encode(&guests[i].request,bytes+i*XCX_PLACEMENT_REQUEST_BYTES);
    (void)xcx_native_session_transport_set_placement(t,bytes);
    for(GuestRequest *g=guests;g<guests+XCX_PLACEMENT_REQUESTS;g++) {
        if(!g->open || !g->spawner)continue;
        Spawner s;int same=spawner_read(g->spawner,&s) && s.bank==g->request.bank && s.row==g->request.row;
        int copy=xcx_native_enemy_receive_placement_copy(g->request.data,g->request.xyz)!=0;
        if(!xcx_native_placement_guest_reask(g->open,copy,same,s.live,s.queued) || !rt_dispatch_lookup(MAIN(0x383090)))continue;
        /* the original's pop of a spawner (queue and flag), as its distance pop makes it */
        (void)call(c,MAIN(0x383090),2,g->spawner,1,0);
        g->reasked++;
        Spawner after;(void)spawner_read(g->spawner,&after);
        if(lines<64){lines++;
            rt_log("native quest placement: guest request %u: the host's enemy is here as a copy; own spawner %llx asked to pop again by the original 0x383090 (state %u -> %u, queued %u -> %u, flags %04x -> %04x)",
                g->request.serial,(unsigned long long)g->spawner,s.state,after.state,s.queued,after.queued,s.flags,after.flags);}
        if(!after.queued)g->open=0;   /* the original queued nothing (its own time, weather or chance terms): not asked again */
    }
}
/* Read-only: the host's spawner after a forced request, every 120 session
   updates, 24 lines: state, flags, living enemies, queue, and the delay the
   original's queue builder drew (+0x2a4, which its per-frame method counts
   down before the update 0x383e40 runs). */
static void host_follow(void) {
    Spawner s;float delay=0;uint64_t built=0;uint32_t gate=0;uint16_t flags2=0;
    if(!followed || follow_lines>=24 || (follow_ticks++%120u))return;
    if(!spawner_read(followed,&s) || !rd(followed+0x2a4,&delay,4) || !rd(followed+0x168,&built,8) || !rd(followed+0x2aa,&flags2,2)){followed=0;return;}
    (void)rd(MAIN(0x26e1db0),&gate,4);
    follow_lines++;
    rt_log("native quest placement: host spawner %llx after the request: state %u flags %04x/%04x live %u queued %u built %u delay %.2f; the per-frame method's gate word (0x26e1db0) %u; its update 0x383e40 ran %u time(s)",
        (unsigned long long)followed,s.state,s.flags,flags2,s.live,s.queued,(unsigned)built,delay,gate,follow_updates);
}
/* 0x383cd0 hook, host: the condition method of the one spawner that stands
   requested for the guest answers "passes" until its enemy is gone.
   Why: the forced request alone was not served (V280 run: state 2, queue
   built, "its update 0x383e40 ran 0 time(s)"). The original serves a queue
   only for spawners its budget pass 0x37e9c0 has put on the manager's pop
   list, and that pass asks this method first (0x37eb98), also for requested
   spawners. The method reads the host's quest state, which says nothing about
   the guest's quest. Every other spawner, and this one outside a request, gets
   the original method. */
static int probing;
int xcx_native_quest_placement_condition(Cpu *c) {
    Spawner s;
    if(!c || !followed || probing || c->x[0]!=followed)return 0;
    if(!xcx_native_placement_condition_stands(spawner_read(followed,&s),s.flags&1u,s.live,(s.flags>>5)&1u)){
        if(lines<64){lines++;rt_log("native quest placement: host spawner %llx: the guest's request no longer stands (flags %04x live %u); its condition is the original's again",
            (unsigned long long)followed,s.flags,s.live);}
        followed=0;return 0;
    }
    c->x[0]=1;return 1;
}
static void host_request(Cpu *c,unsigned slot,const unsigned char *bytes);
static void host_tick(Cpu *c,XcxNativeSessionTransport *t) {
    unsigned char bytes[XCX_PLACEMENT_REQUESTS*XCX_PLACEMENT_REQUEST_BYTES];
    host_follow();
    if(!xcx_native_session_transport_remote_placement(t,bytes))return;
    for(unsigned i=0;i<XCX_PLACEMENT_REQUESTS;i++)host_request(c,i,bytes+i*XCX_PLACEMENT_REQUEST_BYTES);
}
static void host_request(Cpu *c,unsigned slot,const unsigned char *bytes) {
    static uint16_t handled_serial[XCX_PLACEMENT_REQUESTS],reported_serial[XCX_PLACEMENT_REQUESTS];
    XcxPlacementRequest r;
    if(!xcx_native_placement_decode(bytes,&r) || r.serial==handled_serial[slot])return;
#define handled handled_serial[slot]
#define reported reported_serial[slot]
    unsigned walked=0;uint64_t spawner=spawner_find(c,r.bank,r.row,&walked);Spawner s;
    int found=spawner && spawner_read(spawner,&s),own=0;
    if(!found)memset(&s,0,sizeof s);
    if(found && rt_dispatch_lookup(MAIN(0x383cd0))){probing=1;own=(call(c,MAIN(0x383cd0),1,spawner,0,0)&1u)!=0;probing=0;}
    int verdict=xcx_native_placement_host_verdict(found,own,s.live,s.queued,s.state,s.flags&1u);
    if(verdict==XCX_PLACEMENT_HOST_REQUEST && !rt_dispatch_lookup(MAIN(0x3835a4)))verdict=XCX_PLACEMENT_HOST_BUSY;
    uint64_t result=0;Spawner after=s;
    if(verdict==XCX_PLACEMENT_HOST_REQUEST) {
        /* the worker of the script function ForceRequestEnpop (0x3e0300), with its arguments */
        result=call(c,MAIN(0x3835a4),3,spawner,0x64,1);
        (void)spawner_read(spawner,&after);
        followed=spawner;follow_ticks=0;follow_lines=0;follow_updates=0;
    }
    if(reported!=r.serial && lines<64) {lines++;reported=r.serial;
        rt_log("native quest placement: host got guest request %u: bank %u row %u data %u at %.1f %.1f %.1f; own spawner %llx (of %u walked) own condition %d state %u flags %04x live %u queued %u: %s%s",
            r.serial,r.bank,r.row,r.data,r.xyz[0],r.xyz[1],r.xyz[2],(unsigned long long)spawner,walked,own,s.state,s.flags,s.live,s.queued,
            verdict==XCX_PLACEMENT_HOST_REQUEST?"asked with the original forced request 0x3835a4":
            verdict==XCX_PLACEMENT_HOST_PRESENT?"it has an enemy alive or queued; nothing done":
            verdict==XCX_PLACEMENT_HOST_OWN?"the host's own condition passes; left to the host's game":
            verdict==XCX_PLACEMENT_HOST_BUSY?"its enemies are being removed; looked at again":"no such spawner in the loaded area; nothing done",
            verdict==XCX_PLACEMENT_HOST_REQUEST?(result&1u?(after.queued?" (queued)":" (the original queued nothing)"):" (the original refused)"):"");
    }
    /* without a spawner the request is closed too: the search costs a call per spawner, and the
       guest's game asks again (a new serial) at its next area setup */
    if(verdict!=XCX_PLACEMENT_HOST_BUSY)handled=r.serial;
#undef handled
#undef reported
}
void xcx_native_quest_placement_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class) {
    if(!c || !t || !area_class)return;
    if(role==1)host_tick(c,t);else if(role==2)guest_tick(c,t);
}
