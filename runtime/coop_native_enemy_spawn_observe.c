#include "coop_native_enemy_spawn_observe.h"
#include "coop_native_enemies.h"
#include "coop_native_guest_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_quest_placement.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>

static unsigned spawn_count,create_count;
static int enabled(void){const char *v=cfg_get("XCX_NATIVE_SPAWN_OBSERVE");return v && !strcmp(v,"1");}
static int rd(uint64_t p,void *v,size_t n){return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,v,n);}
static uint64_t rel(uint64_t pc){return pc>=MOD_MAIN_BASE && pc<MOD_MAIN_BASE+MOD_MAIN_SIZE?pc-MOD_MAIN_BASE:pc;}
/* Return addresses of the caller chain (x30, then the saved frame records).
   A frame record only needs 8-byte alignment: 0x384aa0 keeps it at sp+0x18
   (V198; a 16-byte test ended every placement chain after 0x384bac). */
static void chain_n(Cpu *c,uint64_t *out,unsigned n){
    out[0]=rel(c->x[30]);uint64_t fp=c->x[29];
    for(unsigned i=1;i<n;i++){
        uint64_t frame[2];
        if(!fp || (fp&7) || !rd(fp,frame,sizeof frame)){out[i]=0;fp=0;continue;}
        out[i]=rel(frame[1]);fp=frame[0];
    }
}
static void chain(Cpu *c,uint64_t out[4]){chain_n(c,out,4);}
/* V198 diagnostic (V197 manual: the quest trigger changed no game flag; the
   area's placements were re-run with the boss on both games): the full caller
   chain of a scripted placement (level 0, w7 1), 12 deep, 16 reports. */
static void scripted_chain(Cpu *c,unsigned role){
    static unsigned reports;uint32_t level=1;
    if(!c || reports>=16 || !rd(c->x[0],&level,4) || level || (uint32_t)c->x[7]!=1)return;
    reports++;uint64_t ch[12];chain_n(c,ch,12);char text[300];int n=0;text[0]=0;
    for(unsigned i=0;i<12 && n>=0 && (size_t)n<sizeof text-20;i++)n+=snprintf(text+n,sizeof text-(size_t)n,"%s%llx",i?"<":"",(unsigned long long)ch[i]);
    rt_log("native spawn observe: scripted placement chain role %u ms %llu data %u: %s",role,(unsigned long long)plat_now_ms(),(unsigned)c->x[3],text);
}
int xcx_native_enemy_spawn_observe(Cpu *c){
    /* Step 3: natural placement spawns are shared or turned away. */
    int natural=xcx_native_enemies_natural_spawn(c);
    scripted_chain(c,natural==2?2u:1u);
    if(natural==2){
        /* V193 diagnostic (V191 manual: the guest lost all control when it reached
           a story quest's boss area; it turns away its own placement spawns,
           sharing the host's): every turned-away placement, 300 at most. */
        static unsigned turned;
        if(c && turned<300){turned++;uint32_t level=0;float xyz[3]={0};
            (void)rd(c->x[0],&level,4);(void)rd(c->x[4],xyz,sizeof xyz);
            uint64_t ch[4];chain(c,ch);
            rt_log("native spawn observe: turned away placement #%u ms %llu callers %llx<%llx<%llx<%llx bank %u ordinal %u data %u level %u w5 %u w7 %u xyz %.1f %.1f %.1f",
                turned,(unsigned long long)plat_now_ms(),(unsigned long long)ch[0],(unsigned long long)ch[1],(unsigned long long)ch[2],
                (unsigned long long)ch[3],(unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],level,(unsigned)c->x[5],(unsigned)c->x[7],
                xyz[0],xyz[1],xyz[2]);}
        /* V195 (V194 manual: the guest reached a story quest's boss spot, its own
           quest script asked for the boss through this placement path and, the
           spawn being turned away, waited with all controls locked; the host's
           shared copy of that boss already stood on the spot): a scripted
           placement (level 0, w7 1) is answered with the guest's ready copy of
           the same enemy (nearest within 150 m since V198), so the quest script tracks the shared boss
           (the original post-placement setup 0x384f70 then runs on it). Other
           placements stay turned away. */
        /* V286 (coop_native_quest_placement.h, xcx_native_placement_bind): a
           spawner a script requested is answered too, whatever the enemy's
           size class. */
        uint32_t level=0;float at[3]={0};
        int requested=c && xcx_native_quest_placement_requested((unsigned)c->x[1],(unsigned)c->x[2]);
        if(c && rd(c->x[0],&level,4) && xcx_native_placement_bind(requested,level,(unsigned)(uint32_t)c->x[7]) && rd(c->x[4],at,sizeof at)){
            uint64_t copy=xcx_native_enemy_receive_bind_placement((uint16_t)c->x[3],at);
            static unsigned binds;
            if(binds<32){binds++;
                rt_log("native spawn observe: scripted placement bank %u ordinal %u data %u at %.1f %.1f %.1f (%s, level %u, size flag %u) %s %llx",
                    (unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],at[0],at[1],at[2],
                    requested?"spawner requested by a script":"not requested",level,(unsigned)(uint32_t)c->x[7],
                    copy?"answered with the host's shared copy":"has no host copy here; turned away",(unsigned long long)copy);}
            /* V274: a boss only the guest's quest asks for (coop_native_quest_placement.h) */
            if(copy)xcx_native_quest_placement_answered((unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3]);
            else xcx_native_quest_placement_turned_away((unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],at);
            if(copy){c->x[0]=copy;return 1;}
        }
        c->x[0]=0;return 1;
    }
    if(natural==1)c->x[6]=1;
    if(!c || !enabled() || spawn_count>=400)return 0;
    spawn_count++;uint32_t level=0;float xyz[3]={0};
    (void)rd(c->x[0],&level,4);(void)rd(c->x[4],xyz,sizeof xyz);
    uint64_t ch[4];chain(c,ch);
    rt_log("native spawn observe: 384c60 #%u ms %llu callers %llx<%llx<%llx<%llx bank %u ordinal %u data %u level %u w5 %u network %u w7 %u xyz %.1f %.1f %.1f",
        spawn_count,(unsigned long long)plat_now_ms(),(unsigned long long)ch[0],(unsigned long long)ch[1],(unsigned long long)ch[2],
        (unsigned long long)ch[3],(unsigned)c->x[1],(unsigned)c->x[2],(unsigned)c->x[3],level,(unsigned)c->x[5],
        (unsigned)c->x[6],(unsigned)c->x[7],xyz[0],xyz[1],xyz[2]);
    return 0;
}
int xcx_native_enemy_create_observe(Cpu *c){
    (void)xcx_native_enemies_natural_create(c);
    if(!c || !enabled() || create_count>=400)return 0;
    create_count++;uint32_t token=0;
    (void)rd(c->x[2],&token,4);
    uint64_t ch[4];chain(c,ch);
    rt_log("native spawn observe: 0fcc90 #%u ms %llu callers %llx<%llx<%llx<%llx data %u level %u token %08x w3 %u w4 %u",
        create_count,(unsigned long long)plat_now_ms(),(unsigned long long)ch[0],(unsigned long long)ch[1],(unsigned long long)ch[2],
        (unsigned long long)ch[3],(unsigned)c->x[0],(unsigned)c->x[1],token,(unsigned)c->x[3],(unsigned)c->x[4]);
    return 0;
}
int xcx_native_enemy_natural_created(Cpu *c){return xcx_native_enemies_natural_created(c);}
int xcx_native_enemy_spawn_returned(Cpu *c){xcx_native_guest_enemies_spawn_returned(c);return 0;}
int xcx_native_enemy_natural_pop_check(Cpu *c){return xcx_native_enemies_natural_pop_check(c);}

/* V265, read-only (investigation doc 5l/5m): the original enemy spawner
   objects that a quest script requests (flag word +0x2a8 bit 0), on both
   games. Nothing is written and every hook returns 0, so the original runs
   unchanged.
   - the script's request 0x3835a4(spawner, w1, force);
   - the per-frame update 0x383e40(spawner): a line whenever the flag word,
     the state byte, the live count or the queue count of a watched spawner
     changed (bit 3 = appeared, bit 5 = extinct);
   - the removal method 0x382ba0(spawner, actor): the spawner before the
     original handles it, the actor (handle, network object, HP) and the
     caller chain, to tell a death from any other removal of a copy. */
typedef struct SpawnerSample {uint64_t spawner;uint32_t id;uint16_t flags;uint8_t state;uint32_t live,queued;} SpawnerSample;
static SpawnerSample watched[24];static unsigned watched_count,spawner_lines;
static unsigned spawner_role(void){const char *s=cfg_get("XCX_NATIVE_SESSION");return !s?0:!strcmp(s,"host")?1:!strcmp(s,"guest")?2:0;}
static int spawner_read(uint64_t spawner,SpawnerSample *s){
    memset(s,0,sizeof *s);s->spawner=spawner;
    return rd(spawner+8,&s->id,4) && rd(spawner+0x2a8,&s->flags,2) && rd(spawner+0x2ac,&s->state,1) &&
        rd(spawner+0x214,&s->live,4) && rd(spawner+0x1cc,&s->queued,4);
}
static SpawnerSample *spawner_watch(const SpawnerSample *now,int add){
    for(unsigned i=0;i<watched_count;i++)if(watched[i].spawner==now->spawner && watched[i].id==now->id)return &watched[i];
    if(!add)return NULL;
    SpawnerSample *w=&watched[watched_count<24?watched_count++:(now->id%24)];
    *w=*now;w->flags=(uint16_t)~now->flags;   /* differs, so the first sample is logged */
    return w;
}
static void spawner_line(const char *what,const SpawnerSample *s){
    uint32_t bank=0,row=0;uint8_t size=0;
    (void)rd(s->spawner+0x4c,&bank,4);(void)rd(s->spawner+0x44,&row,4);(void)rd(s->spawner+0x2b8,&size,1);
    rt_log("native spawner: role %u ms %llu %s: pop id %u bank %u row %u size %u flags %04x (requested %u appeared %u extinct %u) state %u live %u queued %u; read-only",
        spawner_role(),(unsigned long long)plat_now_ms(),what,s->id,bank,row,size,s->flags,s->flags&1u,(s->flags>>3)&1u,(s->flags>>5)&1u,
        s->state,s->live,s->queued);
}
int xcx_native_spawner_update_observe(Cpu *c){
    SpawnerSample now;uint16_t flags=0;
    if(c)xcx_native_quest_placement_update(c->x[0]);
    if(!c || !spawner_role() || !rd(c->x[0]+0x2a8,&flags,2))return 0;
    if(!(flags&1u)){   /* thousands of calls a second: an unwatched natural spawner costs one read */
        unsigned i=0;for(;i<watched_count;i++)if(watched[i].spawner==c->x[0])break;
        if(i==watched_count)return 0;
    }
    if(!spawner_read(c->x[0],&now))return 0;
    SpawnerSample *w=spawner_watch(&now,(flags&1u)!=0);
    if(!w || (w->flags==now.flags && w->state==now.state && w->live==now.live && w->queued==now.queued))return 0;
    *w=now;
    if(spawner_lines<400){spawner_lines++;spawner_line("state at its update",&now);}
    return 0;
}
int xcx_native_spawner_request_observe(Cpu *c){
    static unsigned reports;SpawnerSample now;
    if(!c || !spawner_role() || reports>=64 || !spawner_read(c->x[0],&now))return 0;
    reports++;(void)spawner_watch(&now,1);
    uint64_t ch[6];chain_n(c,ch,6);char what[160];
    snprintf(what,sizeof what,"pop request 0x3835a4 (w1 %u force %u) callers %llx<%llx<%llx<%llx, before",(unsigned)c->x[1],(unsigned)c->x[2]&1u,
        (unsigned long long)ch[0],(unsigned long long)ch[1],(unsigned long long)ch[2],(unsigned long long)ch[3]);
    spawner_line(what,&now);
    return 0;
}
int xcx_native_spawner_removal_observe(Cpu *c){
    static unsigned reports;SpawnerSample now;
    if(!c || !spawner_role() || reports>=96 || !spawner_read(c->x[0],&now))return 0;
    /* every removal at a requested or watched spawner; of the others only those that hold the actor's handle */
    SpawnerSample *w=spawner_watch(&now,(now.flags&1u)!=0);
    uint64_t actor=c->x[1],object=0,battle=0;uint32_t handle=0,pop=0,aflags=0;int32_t hp[2]={-1,-1};uint8_t mark=0;
    (void)rd(actor+8,&handle,4);(void)rd(actor+0x130,&pop,4);(void)rd(actor+0xd0,&aflags,4);(void)rd(actor+0x1c8,&object,8);
    if(rd(actor+0x200,&battle,8) && battle>=0x10000){(void)rd(battle+0x250,hp,8);(void)rd(battle+0x3df9,&mark,1);}
    int listed=0;uint64_t head=0,node=0;
    if(rd(now.spawner+0x1e8,&head,8) && rd(head,&node,8))
        for(unsigned i=0;i<32 && node && node!=head;i++){
            uint32_t h=0;if(!rd(node+0x10,&h,4))break;
            if(h==pop){listed=1;break;}
            if(!rd(node,&node,8))break;
        }
    if(!w && !listed)return 0;
    reports++;
    uint64_t ch[10];chain_n(c,ch,10);char text[260];int n=0;text[0]=0;
    for(unsigned i=0;i<10 && n>=0 && (size_t)n<sizeof text-20;i++)n+=snprintf(text+n,sizeof text-(size_t)n,"%s%llx",i?"<":"",(unsigned long long)ch[i]);
    spawner_line("removal method 0x382ba0, before",&now);
    rt_log("native spawner: role %u removal of actor %llx handle %08x pop handle %08x in this spawner's list %d: actor flags %08x network object %llx HP %d/%d battle mark %u; callers %s; read-only",
        spawner_role(),(unsigned long long)actor,handle,pop,listed,aflags,(unsigned long long)object,hp[0],hp[1],mark,text);
    return 0;
}

int xcx_native_doll_heap_observe(Cpu *c){
    static unsigned reports;
    if(!c || reports>=80)return 0;
    reports++;
    uint32_t h[4]={0},sk[4]={0},group=0;uint8_t mode[4]={0};uint64_t characters=0;(void)rd(MOD_MAIN_BASE+0x1f90530,&characters,8);
    for(unsigned i=0;i<4;i++){(void)rd(MOD_MAIN_BASE+0x1df58d0+0xc+0x14*i,&h[i],4);(void)rd(MOD_MAIN_BASE+0x1df58d0+0x10+0x14*i,&sk[i],4);
        if(characters)(void)rd(characters+0x28+0xb0*i+0x12,&mode[i],1);}
    (void)rd(c->x[0]+0x1f0+0x54ull*(uint32_t)c->x[1]+0x24,&group,4);
    uint64_t ch[8];chain_n(c,ch,8);
    rt_log("native doll heap: ms %llu group index %u asked (first heap id of it %u); x19 %llx x20 %llx x21 %llx x25 %llx; party %08x/%08x/%u %08x/%08x/%u %08x/%08x/%u %08x/%08x/%u (character/Skell/mode); callers %llx<%llx<%llx<%llx<%llx<%llx<%llx<%llx; read-only",
        (unsigned long long)plat_now_ms(),(unsigned)c->x[1],group,(unsigned long long)c->x[19],(unsigned long long)c->x[20],(unsigned long long)c->x[21],(unsigned long long)c->x[25],
        h[0],sk[0],mode[0],h[1],sk[1],mode[1],h[2],sk[2],mode[2],h[3],sk[3],mode[3],
        (unsigned long long)ch[0],(unsigned long long)ch[1],(unsigned long long)ch[2],(unsigned long long)ch[3],(unsigned long long)ch[4],(unsigned long long)ch[5],(unsigned long long)ch[6],(unsigned long long)ch[7]);
    return 0;
}

/* V331, read-only (Active Members is greyed out while a guest is connected and
   no caller of the session question explains it): every distinct caller of
   the party record's state getter 0x33e614 (record +8 -> byte +0x78; 4 is a
   network member), with the time it was first seen, so the callers that
   first ask when the host opens its menu can be read from the log. */
/* V411, read-only, trace builds only: which original routine starts each
   animation of a party member's network copy. 0x331e0(controller, number,
   flag) is the play routine behind the part object's 0x20bdb4 (controller =
   part object +0x18); the controllers of the four party slots are noted by
   the copy trace below. One line per call with the call chain. */
static uint64_t copy_anim_controller[4];
int xcx_native_anim_play_observe(Cpu *c){
    static unsigned lines;
    if(!c || lines>=8000)return 0;
    for(unsigned s=0;s<4;s++)if(copy_anim_controller[s] && c->x[0]==copy_anim_controller[s]) {
        uint64_t ret[5]={0};chain_n(c,ret,5);lines++;
        rt_log("native copy play: tick %llu slot %u animation %u flag %u, called from %llx <- %llx <- %llx <- %llx <- %llx",
            (unsigned long long)frame_step_ticks(),s,(unsigned)(uint32_t)c->x[1],(unsigned)(uint32_t)c->x[2],
            (unsigned long long)ret[0],(unsigned long long)ret[1],(unsigned long long)ret[2],(unsigned long long)ret[3],(unsigned long long)ret[4]);
        break;
    }
    return 0;
}
/* V412, read-only, trace builds only: the animation events that reach a
   party copy's part object. 0x24a1b0(object +0x280, event) is the listener
   the controller's event dispatch 0x31940 calls; a transition registered for
   the event sits at listener +0x380 + 8*event (run 0x24a240), and a copy's
   stop state is entered from there (V411: 0x23aeb0 <- 0x24a244 <- 0x31940).
   One line per event number, slot and "has a transition", when that changes
   or for the first 40 of a kind. */
static uint64_t copy_part_object[4];
int xcx_native_anim_event_observe(Cpu *c){
    static unsigned lines;static uint32_t seen[4][0x134];
    if(!c || lines>=12000)return 0;
    for(unsigned s=0;s<4;s++)if(copy_part_object[s] && c->x[0]==copy_part_object[s]+0x280) {
        uint32_t e=(uint32_t)c->x[1];uint64_t handler=0;
        if(e<=0x133)(void)rd(c->x[0]+0x380+8ull*e,&handler,8);
        uint8_t held=0;float strength=0;(void)rd(copy_part_object[s]+0x298,&strength,4);(void)rd(copy_part_object[s]+0x2c0,&held,1);
        if(e<=0x133){uint32_t *n=&seen[s][e];unsigned key=(handler!=0);
            if((*n>>1)<40 || (*n&1)!=key){*n=(((*n>>1)+1)<<1)|key;lines++;
                rt_log("native copy event: tick %llu slot %u event %x transition %llx, object strength %.2f byte2c0 %u",
                    (unsigned long long)frame_step_ticks(),s,e,(unsigned long long)handler,(double)strength,held);}}
        break;
    }
    return 0;
}
/* V418, read-only, trace builds only: who else hands a party copy's action
   part a movement input. V417: while the copy's update asks strength 0, the
   input history of the changed member's copy keeps receiving strength 1.00
   with an angle in degrees, which only the part's own setters write
   (0x183fc0, 0x1841d0, 0x1848c0: part object +0x290 and +0x298, part +0x200),
   not the copy's update (0x1f8390 stores what it is given). The first 25
   calls of each setter per party slot, with the call chain, then every 200th. */
static uint64_t copy_part[4];
static int part_setter_observe(Cpu *c,unsigned which){
    static unsigned lines,calls[4][3];
    if(!c || lines>=3000)return 0;
    /* V421: matched by the part object the caller's "this" holds at +0x20, not by the part itself:
       the writer V420 looks for may be another component that shares the object. */
    uint64_t this_object=0;(void)rd(c->x[0]+0x20,&this_object,8);
    for(unsigned s=0;s<4;s++)if(copy_part_object[s] && this_object==copy_part_object[s]) {
        unsigned n=++calls[s][which];
        if(n<=25 || n%200==0) {
            uint64_t ret[6]={0};chain_n(c,ret,6);float a=0,b=0;memcpy(&a,&c->v[0],4);memcpy(&b,&c->v[1],4);lines++;
            rt_log("native copy setter: tick %llu slot %u this %llx (the copy's part %llx) setter %s call %u with %.3f %.3f, called from %llx <- %llx <- %llx <- %llx <- %llx <- %llx",
                (unsigned long long)frame_step_ticks(),s,(unsigned long long)c->x[0],(unsigned long long)copy_part[s],which==0?"183fc0":which==1?"1841d0":"1848c0",n,(double)a,(double)b,
                (unsigned long long)ret[0],(unsigned long long)ret[1],(unsigned long long)ret[2],(unsigned long long)ret[3],(unsigned long long)ret[4],(unsigned long long)ret[5]);
        }
        break;
    }
    return 0;
}
int xcx_native_part_setter_a_observe(Cpu *c){return part_setter_observe(c,0);}
int xcx_native_part_setter_b_observe(Cpu *c){return part_setter_observe(c,1);}
int xcx_native_part_setter_c_observe(Cpu *c){return part_setter_observe(c,2);}
/* V420, read-only, trace builds only: what a party copy's part object holds
   as its movement input (+0x290, +0x298) at two more points of a frame, the
   history sampler 0x2219f0 and the object's update 0x2490e0, to see between
   which of them and the copy's update the unexplained input (V417) is
   written. A line when the strength held at that point changes between zero
   and non-zero, and every 60th call while it is non-zero. */
static int object_point_observe(Cpu *c,unsigned which){
    static unsigned lines,calls[4][2];static uint8_t was[4][2];
    if(!c || lines>=4000)return 0;
    for(unsigned s=0;s<4;s++)if(copy_part_object[s] && c->x[0]==copy_part_object[s]) {
        float held[2]={0,0};(void)rd(c->x[0]+0x290,&held[0],4);(void)rd(c->x[0]+0x298,&held[1],4);
        uint8_t strong=held[1]!=0;unsigned n=++calls[s][which];
        if(strong!=was[s][which] || (strong && n%60==0)) {
            uint64_t ret[4]={0};chain_n(c,ret,4);was[s][which]=strong;lines++;
            rt_log("native copy point: tick %llu slot %u at %s the part object holds angle %.2f strength %.2f (call %u), called from %llx <- %llx <- %llx <- %llx",
                (unsigned long long)frame_step_ticks(),s,which?"its update 0x2490e0":"the history sampler 0x2219f0",(double)held[0],(double)held[1],n,
                (unsigned long long)ret[0],(unsigned long long)ret[1],(unsigned long long)ret[2],(unsigned long long)ret[3]);
        }
        break;
    }
    return 0;
}
int xcx_native_object_sampler_observe(Cpu *c){return object_point_observe(c,0);}
int xcx_native_object_update_observe(Cpu *c){return object_point_observe(c,1);}
/* V422, read-only, trace builds only: the part object's own input setter
   0x24a648(object, angle, strength, s2) (virtual, class 0x1c34c18 +0xb0), the
   one writer of +0x290/+0x298 the earlier readouts did not cover. For a
   party copy's object: the first 30 calls per slot and every 120th, with
   the call chain. */
int xcx_native_object_setter_observe(Cpu *c){
    static unsigned lines,calls[4];
    if(!c || lines>=3000)return 0;
    for(unsigned s=0;s<4;s++)if(copy_part_object[s] && c->x[0]==copy_part_object[s]) {
        unsigned n=++calls[s];
        if(n<=30 || n%120==0) {
            uint64_t ret[6]={0};chain_n(c,ret,6);float a=0,b=0;memcpy(&a,&c->v[0],4);memcpy(&b,&c->v[1],4);lines++;
            rt_log("native copy object setter: tick %llu slot %u call %u with angle %.2f strength %.2f, called from %llx <- %llx <- %llx <- %llx <- %llx <- %llx",
                (unsigned long long)frame_step_ticks(),s,n,(double)a,(double)b,
                (unsigned long long)ret[0],(unsigned long long)ret[1],(unsigned long long)ret[2],(unsigned long long)ret[3],(unsigned long long)ret[4],(unsigned long long)ret[5]);
        }
        break;
    }
    return 0;
}
/* V424, read-only, trace builds only: who stops a party member's behaviour
   agent. 0x4c64c(agent) sets the agent's word +0x50 (V423: 1 on every copy
   that stops correctly, 0 on the changed member's copy), stops its runner
   (0x44570) and zeroes the actor's speed. Every call for an agent whose
   actor handle (agent +8) is a party slot's, with the call chain. */
int xcx_native_agent_stop_observe(Cpu *c){
    static unsigned lines;
    if(!c || lines>=400)return 0;
    uint32_t ah=0;if(!rd(c->x[0]+8,&ah,4) || !ah)return 0;
    for(unsigned s=0;s<4;s++){uint32_t h=0;
        if(rd(MOD_MAIN_BASE+0x1df58d0+0xc+0x14*s,&h,4) && h==ah) {
            uint64_t ret[7]={0};chain_n(c,ret,7);lines++;
            rt_log("native agent stop: tick %llu party slot %u actor %08x agent %llx: 0x4c64c called from %llx <- %llx <- %llx <- %llx <- %llx <- %llx <- %llx",
                (unsigned long long)frame_step_ticks(),s,ah,(unsigned long long)c->x[0],(unsigned long long)ret[0],(unsigned long long)ret[1],(unsigned long long)ret[2],
                (unsigned long long)ret[3],(unsigned long long)ret[4],(unsigned long long)ret[5],(unsigned long long)ret[6]);
            break;
        }}
    return 0;
}
int xcx_native_party_state_observe(Cpu *c){
    /* V372, read-only (a guest copy of a host companion stands in the run
       animation: its action part's object holds an unfinished request at
       +0x290 (an angle) and +0x298 (1.0), which a good copy and the host's
       own follower do not have). 0x1f8390(part, s0, s1) is the only writer
       (0x1f8458); it is called from 0x1ff12c (inside 0x1feba8) and, with
       zeros, from 0x20303c. This prints every call for a party member's
       part with its two values and its call chain: who sets the request on
       the copy, and whether anything ever clears it. */
    /* V373: the setter runs on every update of a network copy (from 0x1ff12c
       with the object's movement input, object +0x18c and +0x190, through
       the interface getter 0x44d6c0 -> 0x43e9ec), and it stores only when
       the part object's current state passes its check (0x1f83ac..0x1f8444).
       Printed per party slot: every change of the asked values, and every
       time what the part object holds (+0x290, +0x298) is not what the
       previous call asked for, which is a call that did not store. */
    /* V388, read-only (the guest's copy of a host companion stays in the run
       animation after the companion stopped, a human's copy does not). This
       call sits inside the copy's update 0x1febb0 (return 0x1ff130) after the
       object's getters were read into that function's frame, so everything
       the update received this time is readable here without another hook:
       the velocity block of getter +0x140 (frame -0x80, byte -0x94), the two
       bytes of getter +0x150 (-0x84, -0x88), the movement input of getter
       +0x148 (angle -0x98, strength -0x9c, flags -0x8c, -0x90), the three
       floats of getter +0x118 (-0x60), the update object's bytes +0x20, +0x61
       and word +0x62, and the animation number by the original's reader
       0x1f81a0. One line per party slot whenever any of them changes. */
    {
        static unsigned lines;static struct { int known,moving;uint8_t b[8];uint16_t w;unsigned anim;float strength;uint32_t st[4]; } last[4];
        uint64_t ret[2];chain_n(c,ret,2);uint32_t hd=0;
        /* V419, read-only: every other caller of this setter for a party copy's part (V417: the
           changed member's copy gets strength 1.00 with an angle in degrees from somewhere while
           its update asks 0; V418: not from the part's own setters). */
        {static unsigned olines;uint64_t tobj=0;if(c)(void)rd(c->x[0]+0x20,&tobj,8);if(c && ret[0]!=0x1ff130 && olines<600)for(unsigned q=0;q<4;q++)if(copy_part_object[q] && tobj==copy_part_object[q]){
            float a9=0,b9=0;memcpy(&a9,&c->v[0],4);memcpy(&b9,&c->v[1],4);
            if(a9!=0 || b9!=0){uint64_t r6[6]={0};chain_n(c,r6,6);olines++;
                rt_log("native copy other setter call: tick %llu slot %u 0x1f8390 with %.3f %.3f, called from %llx <- %llx <- %llx <- %llx <- %llx <- %llx",
                    (unsigned long long)frame_step_ticks(),q,(double)a9,(double)b9,(unsigned long long)r6[0],(unsigned long long)r6[1],(unsigned long long)r6[2],(unsigned long long)r6[3],(unsigned long long)r6[4],(unsigned long long)r6[5]);}
            break;}}
        if(c && lines<20000 && ret[0]==0x1ff130 && rd(c->x[0]+8,&hd,4)) {
            unsigned s=9;for(unsigned i=0;i<4;i++){uint32_t h=0;if(rd(MOD_MAIN_BASE+0x1df58d0+0xc+0x14*i,&h,4) && h==hd)s=i;}
            if(s<4) {
                {uint64_t po3=0,ctl=0;(void)rd(c->x[0]+0x20,&po3,8);if(po3)(void)rd(po3+0x18,&ctl,8);copy_anim_controller[s]=ctl;copy_part_object[s]=po3;copy_part[s]=c->x[0];}
                uint64_t fp=c->x[29],self=0;float vel[3]={0},in[2]={0},aux[3]={0};uint8_t b[8]={0};uint16_t w=0;
                (void)rd(c->sp,&self,8);(void)rd(fp-0x80,vel,12);(void)rd(fp-0x9c,in,8);(void)rd(fp-0x60,aux,12);
                (void)rd(fp-0x94,&b[0],1);(void)rd(fp-0x84,&b[1],1);(void)rd(fp-0x88,&b[2],1);(void)rd(fp-0x8c,&b[3],1);(void)rd(fp-0x90,&b[4],1);
                (void)rd(self+0x20,&b[5],1);(void)rd(self+0x61,&b[6],1);(void)rd(self+0x62,&w,2);
                float speed=vel[0]*vel[0]+vel[1]*vel[1]+vel[2]*vel[2];int moving=speed>0.0025f;
                Cpu saved=*c;unsigned mx=__builtin_ia32_stmxcsr();
                unsigned anim=(unsigned)rt_call(c,MOD_MAIN_BASE+0x1f81a0,1,saved.x[0]);
                *c=saved;__builtin_ia32_ldmxcsr(mx);
                int strong=in[0]!=0;
                /* V398: the action component (actor +0x1e0, x26 of 0x1febb0): its state index +0x34,
                   the number of pending events +0x10e0, the list head byte +0x51 and the word +0x10e8
                   (the state the slot function sets through 0x1939dc). */
                uint32_t st[4]={0};uint8_t head=0;
                (void)rd(saved.x[26]+0x34,&st[0],4);(void)rd(saved.x[26]+0x10e0,&st[1],4);(void)rd(saved.x[26]+0x51,&head,1);st[2]=head;(void)rd(saved.x[26]+0x10e8,&st[3],4);
                if(last[s].known && memcmp(st,last[s].st,sizeof st) && lines<20000){lines++;
                    rt_log("native copy state: tick %llu slot %u anim %u state %u events %u head %u word10e8 %08x strength %.2f",
                        (unsigned long long)frame_step_ticks(),s,anim,st[0],st[1],st[2],st[3],(double)in[0]);}
                /* V399: the pending events themselves (list at component +0x38, 0x20 bytes each, next index
                   in byte +0x19, head index in +0x51; 0x1924e0), whenever their number changed and is not 0. */
                if(last[s].known && st[1] && st[1]!=last[s].st[1] && lines<20000) {
                    char text[700];size_t used=0;unsigned idx=head,n=0;text[0]=0;
                    while(idx && n<8 && used<sizeof text-80) {
                        unsigned char e[0x20]={0};if(!rd(saved.x[26]+0x38+0x20ull*idx,e,sizeof e))break;
                        used+=(size_t)snprintf(text+used,sizeof text-used," [%u:",idx);
                        for(unsigned k=0;k<0x20 && used<sizeof text-4;k++)used+=(size_t)snprintf(text+used,sizeof text-used,"%02x",e[k]);
                        used+=(size_t)snprintf(text+used,sizeof text-used,"]");
                        idx=e[0x19];n++;
                    }
                    lines++;rt_log("native copy events: tick %llu slot %u anim %u:%s",(unsigned long long)frame_step_ticks(),s,anim,text);
                }
                /* V409, read-only: what the part's object holds from the previous request (+0x290 angle,
                   +0x298 strength; 0x1f8390 stores them only while the object's current type is the one
                   at 0x1ff9ba0 or derived from it), next to what this call brings. */
                {uint64_t po2=0;float held[2]={0,0};static uint8_t held_strong[8];static unsigned held_lines;
                 (void)rd(saved.x[0]+0x20,&po2,8);if(po2){(void)rd(po2+0x290,&held[0],4);(void)rd(po2+0x298,&held[1],4);}
                 uint8_t hs=(uint8_t)((held[1]!=0)|((in[0]!=0)<<1));
                 if(s<8 && hs!=held_strong[s] && held_lines<6000){held_lines++;held_strong[s]=hs;
                    rt_log("native copy held: tick %llu slot %u anim %u part object %llx holds angle %.2f strength %.2f, this call brings strength %.2f",
                        (unsigned long long)frame_step_ticks(),s,anim,(unsigned long long)po2,(double)held[0],(double)held[1],(double)in[0]);}}
                /* V410, read-only: the copy's facing (actor +0x64, radians; the setter 0x1841d0 turns the
                   request's angle into degrees relative to it) beside the angle this call brings. */
                {static uint64_t face_tick[8];static unsigned face_lines;uint64_t t=frame_step_ticks();
                 if(s<8 && t-face_tick[s]>=20 && face_lines<8000){float facing=0,pos[3]={0,0,0};face_tick[s]=t;face_lines++;
                    (void)rd(saved.x[24]+0x64,&facing,4);(void)rd(saved.x[24]+0x50,pos,12);
                    rt_log("native copy face: tick %llu slot %u anim %u facing %.3f rad, call angle %.2f strength %.2f, actor+0x50 %.2f %.2f %.2f",
                        (unsigned long long)t,s,anim,(double)facing,(double)in[1],(double)in[0],(double)pos[0],(double)pos[1],(double)pos[2]);}}
                /* V415, read-only: the parameters of the copy's animation controller, read from its
                   own table (controller +0x1c08: pairs of id and index, count +0x1c40; values at
                   [controller +0x350] + 0x18*index + 0x10; 0x32fc0, 0x33160, 0x383f0). The controller's
                   graph turns them into the events the listener gets (0x24 stop, 0x8d run, 0xa0 start;
                   V413), so a copy that gets no stop event should differ here. Changes only. */
                {static uint32_t pv[4][160];static uint8_t pk[4];static unsigned plines;uint64_t ctl=copy_anim_controller[s],tab=0,vals=0;uint32_t count=0;
                 if(ctl && plines<9000 && rd(ctl+0x1c40,&count,4) && rd(ctl+0x1c08,&tab,8) && rd(ctl+0x350,&vals,8) && tab && vals) {
                    if(count>160)count=160;
                    char text[900];size_t used=0;text[0]=0;
                    for(uint32_t k=0;k<count && used<sizeof text-40;k++) {
                        uint32_t pair[2]={0,0},raw=0;if(!rd(tab+8ull*k,pair,8) || (int32_t)pair[1]<0)continue;
                        if(!rd(vals+0x18ull*pair[1]+0x10,&raw,4))continue;
                        float now_v,old_v;memcpy(&now_v,&raw,4);memcpy(&old_v,&pv[s][k],4);
                        int changed=raw!=pv[s][k];
                        if(changed && raw>0xffffu && pv[s][k]>0xffffu){float d=now_v-old_v;if(d<0)d=-d;if(d<0.15f)changed=0;}
                        if(pk[s] && changed)used+=(size_t)snprintf(text+used,sizeof text-used," %x:%08x(%.2f)",pair[0],raw,(double)now_v);
                        if(changed || !pk[s])pv[s][k]=raw;
                    }
                    pk[s]=1;
                    if(used){plines++;rt_log("native copy params: tick %llu slot %u anim %u strength %.2f:%s",(unsigned long long)frame_step_ticks(),s,anim,(double)in[0],text);}
                 }}
                /* V416, read-only: the active nodes of the copy's animation graph (controller +0x1b38:
                   ids, count +0x1b40), the list the part object's update 0x2490e0 walks to run the
                   state registered for each id (object +0x600 + 8*id), and the object's layers
                   (object +0xc0: pairs of id and flag, count +0x140). On change. */
                {static uint32_t sum[4];static unsigned nlines;uint64_t ctl=copy_anim_controller[s],po4=copy_part_object[s],list=0,layers=0;uint32_t n=0;
                 if(ctl && po4 && nlines<6000 && rd(ctl+0x1b40,&n,4) && rd(ctl+0x1b38,&list,8) && list) {
                    if(n>24)n=24;
                    char text[500];size_t used=0;text[0]=0;uint32_t h=n*2654435761u;
                    for(uint32_t k=0;k<n && used<sizeof text-60;k++){int32_t id=0;uint64_t handler=0;(void)rd(list+4ull*k,&id,4);
                        if(id>=0 && id<=0x133)(void)rd(po4+0x600+8ull*(uint32_t)id,&handler,8);
                        h=(h^(uint32_t)id)*16777619u;used+=(size_t)snprintf(text+used,sizeof text-used," %x%s",(unsigned)id,handler?"":"(none)");}
                    (void)rd(po4+0x140,&layers,8);if(layers>6)layers=6;
                    used+=(size_t)snprintf(text+used,sizeof text-used," | layers");
                    for(uint64_t k=0;k<layers && used<sizeof text-30;k++){uint32_t pair[2]={0,0};(void)rd(po4+0xc0+8*k,pair,8);
                        h=(h^pair[0]^(pair[1]<<16))*16777619u;used+=(size_t)snprintf(text+used,sizeof text-used," %x:%u",pair[0],pair[1]);}
                    if(h!=sum[s]){sum[s]=h;nlines++;rt_log("native copy nodes: tick %llu slot %u anim %u strength %.2f:%s",(unsigned long long)frame_step_ticks(),s,anim,(double)in[0],text);}
                 }}
                /* V417, read-only: what the run state's "may stop" question 0x2380e0 reads. It wants
                   the newest N samples (N = int parameter 0xb9) of the object's input history (object
                   +0x2c78, 0xc bytes each: angle, strength, own index +8, next +9, previous +0xa; newest
                   index in byte +0x2c82; count +0x2d0c; filled by 0x2219f0 from object +0x290/+0x298) to
                   have a strength of at most T (float parameter 0x1b), and count >= N-1. Printed while
                   the copy is in the run animation with strength 0 asked, every 8th update. */
                {static unsigned hlines;static uint64_t htick[4];uint64_t po5=copy_part_object[s],ctl=copy_anim_controller[s],t=frame_step_ticks();
                 if(po5 && ctl && anim==212 && in[0]==0 && hlines<1500 && t-htick[s]>=16) {
                    htick[s]=t;hlines++;
                    uint32_t count=0,pcount=0;uint64_t tab=0,vals=0;uint8_t newest=0;int32_t nparam=-1;float tparam=-1;
                    (void)rd(po5+0x2d0c,&count,4);(void)rd(po5+0x2c82,&newest,1);
                    if(rd(ctl+0x1c40,&pcount,4) && rd(ctl+0x1c08,&tab,8) && rd(ctl+0x350,&vals,8) && tab && vals)
                        for(uint32_t k=0;k<pcount && k<400;k++){uint32_t pair[2]={0,0};if(!rd(tab+8ull*k,pair,8) || (int32_t)pair[1]<0)continue;
                            if(pair[0]==0xb9)(void)rd(vals+0x18ull*pair[1]+0x10,&nparam,4);
                            if(pair[0]==0x1b)(void)rd(vals+0x18ull*pair[1]+0x10,&tparam,4);}
                    char text[400];size_t used=0;text[0]=0;unsigned idx=newest;
                    for(unsigned k=0;k<11 && used<sizeof text-40;k++){unsigned char e[0xc]={0};if(idx>=11 || !rd(po5+0x2c78+0xcull*idx,e,sizeof e))break;
                        float a2,s2;memcpy(&a2,e,4);memcpy(&s2,e+4,4);used+=(size_t)snprintf(text+used,sizeof text-used," [%u: %.1f %.2f]",idx,(double)a2,(double)s2);idx=e[0xa];}
                    float heldnow[2]={0,0};(void)rd(po5+0x290,&heldnow[0],4);(void)rd(po5+0x298,&heldnow[1],4);
                    rt_log("native copy history: tick %llu slot %u in the run animation with strength 0 asked: N %d T %.3f count %u newest %u, object holds %.2f %.2f; newest first:%s",
                        (unsigned long long)t,s,nparam,(double)tparam,count,newest,(double)heldnow[0],(double)heldnow[1],text);
                 }}
                /* V423, read-only: the copy's entry in the original's behaviour list. V422: the changed
                   member's copy gets its stray movement input from 0x1ee8ec <- 0x47098 <- 0x413f0 <-
                   0x4bc38 <- 0x4a960, the per-agent update of the manager whose address is at 0x1d55620 (list at manager
                   +0x18, 0x10 bytes each: agent, next index in byte +9; first index in byte +0x21). The
                   agent update 0x4bc38 runs its behaviour only when its pause word +0x150 and word +0x21c
                   are 0 and the question vtable +0x298 of the actor's component +0x200 answers 0. Printed
                   per slot when any of it changes: the agent of this actor (handle at agent +8), those
                   words, and the address of the component's question. */
                {static uint64_t sig[4];static unsigned alines;uint64_t mgrp=0,mgr=0,agent=0,comp=0,cvt=0,question=0;uint8_t idx=0;unsigned walked=0;
                 uint32_t pause=0,w21c=0,w50=0;
                 if(alines<1500 && rd(MOD_MAIN_BASE+0x1d55620,&mgrp,8) && mgrp && (mgr=mgrp)!=0 && rd(mgr+0x21,&idx,1)) {
                    while(idx && walked<200){uint64_t e=mgr+0x18+0x10ull*idx,ag=0;uint32_t ah=0;walked++;
                        if(!rd(e,&ag,8))break;
                        if(ag && rd(ag+8,&ah,4) && ah==hd){agent=ag;break;}
                        if(!rd(e+9,&idx,1))break;}
                    if(agent){(void)rd(agent+0x150,&pause,4);(void)rd(agent+0x21c,&w21c,4);(void)rd(agent+0x50,&w50,4);}
                    (void)rd(saved.x[24]+0x200,&comp,8);if(comp && rd(comp,&cvt,8) && cvt)(void)rd(cvt+0x298,&question,8);
                    /* V425: more of the agent: its id +0x10, mode +0x2c, byte +0x2b6 (set by one of its
                       messages, 0x4cf24; the message handler 0x4c71c ignores several messages while it is
                       set), the mask +0x234 and the result of its last decision +0x220; word +0x50 is part
                       of what counts as a change. */
                    uint32_t a10=0,a2c=0,a220=0;uint16_t a234=0;uint8_t a2b6=0;
                    if(agent){(void)rd(agent+0x10,&a10,4);(void)rd(agent+0x2c,&a2c,4);(void)rd(agent+0x220,&a220,4);(void)rd(agent+0x234,&a234,2);(void)rd(agent+0x2b6,&a2b6,1);}
                    uint64_t g=agent^((uint64_t)pause<<1)^((uint64_t)w21c<<17)^(question<<3)^((uint64_t)w50<<40)^((uint64_t)a2c<<42)^((uint64_t)a2b6<<46)^((uint64_t)a220<<47);
                    if(g!=sig[s]){sig[s]=g;alines++;
                        rt_log("native copy agent: tick %llu slot %u actor %08x: behaviour agent %llx (list entries walked %u), pause word %u, word21c %u, word50 %u, id %u mode %u byte2b6 %u mask234 %04x decision %u; component +0x200 %llx class %llx question %llx",
                            (unsigned long long)frame_step_ticks(),s,hd,(unsigned long long)agent,walked,pause,w21c,w50,a10,a2c,a2b6,a234,a220,(unsigned long long)comp,
                            (unsigned long long)(cvt?cvt-MOD_MAIN_BASE:0),(unsigned long long)(question?question-MOD_MAIN_BASE:0));}
                 }}
                memcpy(last[s].st,st,sizeof st);
                if(!last[s].known || moving!=last[s].moving || memcmp(b,last[s].b,6) || anim!=last[s].anim || strong!=(last[s].strength!=0)) {
                    lines++;
                    {uint8_t kind=0;uint32_t aflags=0;uint64_t po=0,pvt=0;(void)rd(saved.x[24]+0xb4,&kind,1);(void)rd(saved.x[24]+0xd0,&aflags,4);(void)rd(saved.x[0]+0x20,&po,8);if(po)(void)rd(po,&pvt,8);
                    rt_log("native copy kind: tick %llu slot %u actor %08x kind %u flags %08x part object class %llx",(unsigned long long)frame_step_ticks(),s,hd,kind,aflags,(unsigned long long)(pvt-MOD_MAIN_BASE));}
                    rt_log("native copy trace: tick %llu slot %u anim %u moving %d speed2 %.4f vel %.3f %.3f %.3f vbyte %u g150 %u %u input angle %.2f strength %.2f flags %u %u g118 %.3f %.3f %.3f self+20 %u +61 %u +62 %u",
                        (unsigned long long)frame_step_ticks(),s,anim,moving,(double)speed,(double)vel[0],(double)vel[1],(double)vel[2],b[0],b[1],b[2],
                        (double)in[1],(double)in[0],b[3],b[4],(double)aux[0],(double)aux[1],(double)aux[2],b[5],b[6],(unsigned)w);
                    last[s].known=1;last[s].moving=moving;memcpy(last[s].b,b,8);last[s].anim=anim;last[s].strength=in[0];last[s].w=w;
                }
            }
        }
    }
    static unsigned reports;static float asked[4][2];static int known[4];static unsigned unstored[4];
    uint32_t handle=0;float angle,weight,held[2]={0,0};
    if(!c || reports>=400 || !rd(c->x[0]+8,&handle,4))return 0;
    memcpy(&angle,&c->v[0],4);memcpy(&weight,&c->v[1],4);
    unsigned slot=9;for(unsigned i=0;i<4;i++){uint32_t h=0;if(rd(MOD_MAIN_BASE+0x1df58d0+0xc+0x14*i,&h,4) && h==handle)slot=i;}
    if(slot>3)return 0;
    uint64_t part_object=0;(void)rd(c->x[0]+0x20,&part_object,8);
    if(part_object){(void)rd(part_object+0x290,&held[0],4);(void)rd(part_object+0x298,&held[1],4);}
    int skipped=known[slot] && (held[0]!=asked[slot][0] || held[1]!=asked[slot][1]);
    int changed=!known[slot] || angle!=asked[slot][0] || weight!=asked[slot][1];
    if(skipped)unstored[slot]++;
    if(changed || (skipped && (unstored[slot]<=3 || !(unstored[slot]%300)))) {
        reports++;
        uint64_t ch[3];chain_n(c,ch,3);uint64_t cls=part_object?0:0;(void)cls;
        rt_log("native menu: tick %llu turn request 0x1f8390 for party slot %u (actor %08x): asked angle %.2f weight %.2f (before: %.2f %.2f); the part object holds %.2f %.2f%s, calls that did not store so far %u; caller %llx; read-only",
            (unsigned long long)frame_step_ticks(),slot,handle,(double)angle,(double)weight,(double)asked[slot][0],(double)asked[slot][1],
            (double)held[0],(double)held[1],skipped?" (the previous call did not store)":"",unstored[slot],(unsigned long long)ch[0]);
    }
    asked[slot][0]=angle;asked[slot][1]=weight;known[slot]=1;
    return 0;
}

/* V376 opening diagnostics. Read the borrowed resource before the original operates on it.
   Only the unusual case is logged every time: an unreadable header or a null table, what the V384 crash below
   read. The ordinary construct, replace, delete and destroy of a layout pane are counted and only the first
   ones logged. Opening or closing the map handles about 8000 panes, and a line for each one, written straight
   to the log file (runtime/main.c rt_log_raw), froze a guest's game for 2.5 to 8 s while the map opened or
   closed, during the first online test between two homes. The hooks read and return either way, so the game
   is unchanged. */
#define OPENING_ROUTINE_LINES 64
#define OPENING_UNUSUAL_LINES 512
static int opening_resource(Cpu *c, const char *event, int incoming, int update) {
    static atomic_uint routine, unusual;
    uint64_t owner = c->x[0], previous = 0;
    uint32_t header[9] = {0};
    int readable = rd(owner + 0xe0, &previous, sizeof previous);
    uint64_t resource = incoming ? c->x[1] : previous;
    int header_ok = rd(resource, header, sizeof header);
    int odd = !header_ok || header[8] == 0;
    if (update && !odd) return 0;
    unsigned n = odd ? atomic_fetch_add(&unusual, 1) + 1 : atomic_fetch_add(&routine, 1) + 1;
    if (odd ? n <= OPENING_UNUSUAL_LINES : n <= OPENING_ROUTINE_LINES) {
        rt_log("opening resource: %s owner %llx prior %llx read %d resource %llx header-read %d magic %08x version %08x table %08x caller %llx",
               event, (unsigned long long)owner, (unsigned long long)previous, readable,
               (unsigned long long)resource, header_ok, header[0], header[1], header[8],
               (unsigned long long)rel(c->x[30]));
    } else if (!odd && !(n % 50000)) {
        rt_log("opening resource: %u ordinary pane events so far (the first %u logged), %u unusual", n, OPENING_ROUTINE_LINES,
               atomic_load(&unusual));
    }
    return 0;
}
int xcx_opening_construct(Cpu *c) { return opening_resource(c, "construct", 1, 0); }
int xcx_opening_replace(Cpu *c) { return opening_resource(c, "replace", 1, 0); }
/* V384 (the intermittent crash of the opening after character creation, in
   co-op and alone: logs opening-ui-trace-20261125-205226-host and the runs
   of docs/opening-ui-lifetime-20261125.md). Read in the original:
   - a window wrapper's destructor 0x914fa0 closes its pane (the pane's
     method +0x10, 0xa23f70 for the layout pane class 0x1c94318), which only
     marks the pane for retirement; the pane stays in the tree and is
     destroyed later by the UI manager's list pass (0xa2a190 -> the pane's
     deleting destructor 0xa2fca4 -> 0xa2fac0);
   - the same destructor then drops the wrapper's reference to the layout
     resource handle (wrapper +0x30, count at handle +8; 0x914ff4..0x91501c)
     and its source (wrapper +0x28), so the resource's storage can be freed
     at once;
   - the pane keeps the raw resource address at +0xe0 and its update
     (0xa31e20 from the tree pass 0xa2a4d0) reads the table at resource
     +0x20 until the pane is destroyed.
   When the tree pass visits the marked pane before the list pass destroys
   it and the freed storage has been given out again in between (here the
   next layout file was unpacked into it: header LAGP, table offset 0), the
   update reads a null table: the access violation at 0xa31e20. The original
   has no reference from the pane to the handle; nothing in it orders the
   two passes against the release.
   Correction, with the original's own counting: at the wrapper's
   destructor the handle gets one more reference on behalf of the pane
   (only for a pane of that class, recognised by its deleting destructor),
   and that reference is released the way the original releases one
   (atomic decrement, the handle's deleting method +8 at zero) after the
   pane's destructor 0xa2fac0 has run: at the next call of either routine.
   Nothing else is changed; a pane of another class and a table that is
   full keep the original's behaviour. */
#include <stdatomic.h>
#define PANE_HOLDS 96
static struct { uint64_t pane, handle; } pane_hold[PANE_HOLDS];
static uint64_t pane_release[PANE_HOLDS];
static atomic_flag pane_hold_lock = ATOMIC_FLAG_INIT;
static unsigned pane_holds_taken, pane_holds_released, pane_holds_full;
static void pane_hold_lock_take(void) { while (atomic_flag_test_and_set_explicit(&pane_hold_lock, memory_order_acquire)) { } }
static void pane_hold_lock_drop(void) { atomic_flag_clear_explicit(&pane_hold_lock, memory_order_release); }
/* The references of panes already destroyed are given back (never the one of a pane whose
   destructor is the call this hook stands in front of). */
static void pane_hold_release_due(Cpu *c) {
    uint64_t due[PANE_HOLDS]; unsigned n = 0;
    pane_hold_lock_take();
    for (unsigned i = 0; i < PANE_HOLDS; i++) if (pane_release[i]) { due[n++] = pane_release[i]; pane_release[i] = 0; }
    pane_hold_lock_drop();
    for (unsigned i = 0; i < n; i++) {
        uint64_t handle = due[i], table = 0, method = 0;
        if (!rd(handle, &table, 8) || !rd(table + 8, &method, 8)) continue;
        uint32_t left = atomic_fetch_sub_explicit((_Atomic uint32_t *)(uintptr_t)(handle + 8), 1, memory_order_acq_rel) - 1;
        pane_holds_released++;
        if (!left && method) {
            Cpu saved = *c;
#if defined(__aarch64__)
            uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
#else
            unsigned mxcsr = __builtin_ia32_stmxcsr();
#endif
            (void)rt_call(c, method, 1, handle);
            *c = saved;
#if defined(__aarch64__)
            rt_set_fpcr(fpcr); rt_set_fpsr(fpsr);
#else
            __builtin_ia32_ldmxcsr(mxcsr);
#endif
        }
        if (pane_holds_released <= 8 || !(pane_holds_released % 200))
            rt_log("ui pane resource: reference of a destroyed pane released: handle %llx, %u left%s; %u taken, %u released so far",
                   (unsigned long long)handle, left, left ? "" : " (the handle's own deleting method was called)", pane_holds_taken, pane_holds_released);
    }
}
int xcx_opening_destroy(Cpu *c) {
    if (c) {
        uint64_t pane = c->x[0];
        pane_hold_release_due(c);
        pane_hold_lock_take();
        for (unsigned i = 0; i < PANE_HOLDS; i++) if (pane_hold[i].pane == pane && pane) {
            for (unsigned k = 0; k < PANE_HOLDS; k++) if (!pane_release[k]) { pane_release[k] = pane_hold[i].handle; break; }
            pane_hold[i].pane = pane_hold[i].handle = 0;
        }
        pane_hold_lock_drop();
    }
    return opening_resource(c, "destroy", 0, 0);
}
int xcx_opening_delete(Cpu *c) { return opening_resource(c, "delete", 0, 0); }
int xcx_opening_update(Cpu *c) { return opening_resource(c, "update", 0, 1); }

int xcx_opening_wrapper_release(Cpu *c) {
    uint64_t wrapper = c->x[0], pane = 0, handle = 0, resource = 0;
    uint32_t refs = 0, header = 0;
    {   /* V384: one reference for the pane until its destructor has run (see above) */
        uint64_t table = 0, deleting = 0, held_resource = 0;
        pane_hold_release_due(c);
        if (rd(wrapper + 0x38, &pane, 8) && pane && rd(wrapper + 0x30, &handle, 8) && handle &&
            rd(pane, &table, 8) && rd(table + 8, &deleting, 8) && deleting == MOD_MAIN_BASE + 0xa2fca4 &&
            rd(pane + 0xe0, &held_resource, 8) && held_resource && rd(handle + 8, &refs, 4) && refs) {
            int slot = -1, known = 0;
            pane_hold_lock_take();
            for (unsigned i = 0; i < PANE_HOLDS; i++) {
                if (pane_hold[i].pane == pane) known = 1;
                else if (!pane_hold[i].pane && slot < 0) slot = (int)i;
            }
            if (!known && slot >= 0) { pane_hold[slot].pane = pane; pane_hold[slot].handle = handle; }
            pane_hold_lock_drop();
            if (!known && slot >= 0) {
                atomic_fetch_add_explicit((_Atomic uint32_t *)(uintptr_t)(handle + 8), 1, memory_order_acq_rel);
                pane_holds_taken++;
                if (pane_holds_taken <= 8 || !(pane_holds_taken % 200))
                    rt_log("ui pane resource: pane %llx keeps a reference to handle %llx (resource %llx, %u references before) until its destructor has run; %u taken so far",
                           (unsigned long long)pane, (unsigned long long)handle, (unsigned long long)held_resource, refs, pane_holds_taken);
            } else if (!known && !pane_holds_full++) {
                rt_log("ui pane resource: the table of %u panes is full; this pane keeps the original's behaviour", PANE_HOLDS);
            }
        }
        pane = handle = 0; refs = 0;
    }
    if (rd(wrapper + 0x38, &pane, sizeof pane) &&
        rd(pane + 0xe0, &resource, sizeof resource) &&
        rd(resource, &header, sizeof header) && header == 0x4448414c &&
        rd(wrapper + 0x30, &handle, sizeof handle) &&
        rd(handle + 8, &refs, sizeof refs)) {
        // Every menu or map that opens or closes releases thousands of these wrappers; a line for each one made
        // a guest's log mostly this line and stalled a slow disk for seconds at a time, so only the first few are
        // written and after that a count (the same budget as opening_resource's ordinary pane events).
        static atomic_uint releases;
        unsigned n = atomic_fetch_add(&releases, 1) + 1;
        if (n <= OPENING_ROUTINE_LINES)
            rt_log("opening wrapper release: pane %llx resource %llx handle %llx references %u",
                   (unsigned long long)pane, (unsigned long long)resource,
                   (unsigned long long)handle, refs);
        else if (!(n % 50000))
            rt_log("opening wrapper release: %u so far (the first %u logged)", n, OPENING_ROUTINE_LINES);
    }
    return 0;
}
