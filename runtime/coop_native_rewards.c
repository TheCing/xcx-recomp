#include "coop_native_rewards.h"
#include "coop_native_admission.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdio.h>
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

int xcx_native_rewards_session_site(uint64_t main,uint64_t lr) {
    return lr==main+0x6aa04?1:lr==main+0x6b5a8?2:lr==main+0xfec64?3:lr==main+0xcff80?4:0;
}
static unsigned local_role(void) {
    const char *s=cfg_get("XCX_NATIVE_SESSION");
    return !s?0:!strcmp(s,"host")?1:!strcmp(s,"guest")?2:0;
}
static int pointer(uint64_t p){return p>=0x10000 && p<RT_ADDRESS_LIMIT-0x10000 && !(p&7);}
static uint64_t u64at(uint64_t p){uint64_t v=0;return pointer(p)&&plat_mem_read(p,&v,8)?v:0;}
static void rate_line(const char *what,uint64_t record);
static unsigned participation(void) {
    uint64_t combat=u64at(u64at(MAIN(0x1d55678)));uint32_t v=0;
    return pointer(combat)&&plat_mem_read(combat+0x2e8,&v,4)?v:0xffffffffu;
}
/* Character records as 0x34a8c0(index) returns them, index 0..22:
   [MAIN(0x1dc1408)] + index*0x7f8 + 0xf8; level byte +0x7a, experience u32
   +0x7c (0x6b160, 0x6b164). Read-only. */
enum { RECORDS=23 };
static struct { uint32_t exp;uint8_t level,valid; } before[RECORDS];
static unsigned grants[5],deaths,drops,after_reports,pending;
static uint64_t last_after_ms;
static uint64_t record_address(unsigned index) {
    uint64_t base=u64at(MAIN(0x1dc1408));
    return pointer(base)&&index<RECORDS?base+(uint64_t)index*0x7f8+0xf8:0;
}
static int record_read(unsigned index,uint8_t *level,uint32_t *exp) {
    uint64_t r=record_address(index);
    return r&&plat_mem_read(r+0x7a,level,1)&&plat_mem_read(r+0x7c,exp,4);
}
/* V245 readouts for the saved-rewards check: the whole of character record
   0 before a grant (to list every 16-bit word the original changed, class
   points among them), and one line with the records as loaded, at the first
   session-term question of a run. Read-only. */
enum { RECORD_BYTES=0x7f8 };
static unsigned char whole_before[RECORD_BYTES];static int whole_valid;
static void snapshot(void) {
    for(unsigned i=0;i<RECORDS;i++)before[i].valid=(uint8_t)record_read(i,&before[i].level,&before[i].exp);
    uint64_t r=record_address(0);
    whole_valid=r&&plat_mem_read(r,whole_before,RECORD_BYTES);
    pending=1;
}
static void whole_changes(void) {
    static unsigned char now[RECORD_BYTES];
    uint64_t r=record_address(0);
    if(!whole_valid || !r || !plat_mem_read(r,now,RECORD_BYTES))return;
    char text[600];size_t used=0;unsigned changed=0;text[0]=0;
    for(unsigned off=0;off+2<=RECORD_BYTES;off+=2) {
        uint16_t a,b;memcpy(&a,whole_before+off,2);memcpy(&b,now+off,2);
        if(a==b)continue;
        changed++;
        if(used<sizeof text-40)used+=(size_t)snprintf(text+used,sizeof text-used," +%x: %u -> %u;",off,(unsigned)a,(unsigned)b);
    }
    rt_log("native rewards: role %u character record 0, 16-bit words changed by the grant: %u%s",local_role(),changed,changed?text:" (none)");
}
/* V246 readout for the item check (automated runs only: needs shots_dir).
   The original save routine (0xf840) copies 0xaa1f0 bytes from
   [[MAIN(0x1d54e38)]]+0xb0 into its file buffer: that block is what a save
   holds. It is written to a file in the run's screenshot directory as
   loaded, before a kill's grant and 5, 20 and 45 s after it, so that what
   the Battle Spoils window gave can be compared outside the game, and with
   the block the next session loads. Read-only; nothing is written to the
   game. */
enum { SAVE_BLOCK=0xaa1f0 };
static void save_block_dump(const char *tag) {
    static unsigned char block[SAVE_BLOCK];static unsigned dumps;
    const char *dir=cfg_get("XCX_SHOTS_DIR");
    if(!dir || !local_role() || dumps>=64)return;
    uint64_t base=u64at(u64at(MAIN(0x1d54e38)));
    if(!pointer(base) || !plat_mem_read(base+0xb0,block,SAVE_BLOCK))return;
    char path[600];snprintf(path,sizeof path,"%s/savedata-%02u-%s.bin",dir,dumps,tag);
    FILE *f=fopen(path,"wb");
    if(!f)return;
    size_t wrote=fwrite(block,1,SAVE_BLOCK,f);fclose(f);
    uint32_t hash=2166136261u;for(unsigned i=0;i<SAVE_BLOCK;i++){hash^=block[i];hash*=16777619u;}
    rt_log("native rewards: role %u save block copy %u (%s): %u bytes, hash %08x, file savedata-%02u-%s.bin; read-only",
        local_role(),dumps,tag,(unsigned)wrote,hash,dumps,tag);
    dumps++;
}
static uint64_t grant_ms;static unsigned grant_stage,before_dumps;
static void save_block_tick(void) {
    static const unsigned at[3]={5000,20000,45000};static const char *tag[3]={"after5","after20","after45"};
    if(!grant_ms || grant_stage>=3)return;
    if(plat_now_ms()-grant_ms<at[grant_stage])return;
    save_block_dump(tag[grant_stage++]);
}
static void start_line(void) {
    static int done;static uint64_t first_try;
    if(done || !local_role())return;
    uint64_t now=plat_now_ms();
    if(!first_try)first_try=now;
    if(now-first_try<20000)return;          /* the save is loaded and the world is up */
    static unsigned char whole[RECORD_BYTES];
    uint64_t r=record_address(0);uint8_t level=0;uint32_t exp=0;
    if(!r || !plat_mem_read(r,whole,RECORD_BYTES) || !record_read(0,&level,&exp))return;
    done=1;
    save_block_dump("loaded");
    uint64_t sum=0;unsigned read=0;
    for(unsigned i=0;i<RECORDS;i++){uint8_t l;uint32_t e;if(record_read(i,&l,&e)){sum+=e;read++;}}
    uint32_t hash=2166136261u;for(unsigned i=0;i<RECORD_BYTES;i++){hash^=whole[i];hash*=16777619u;}
    char words[200];size_t used=0;words[0]=0;
    for(unsigned off=0x2e8;off<0x308 && used<sizeof words-12;off+=2){uint16_t w;memcpy(&w,whole+off,2);used+=(size_t)snprintf(words+used,sizeof words-used," %u",(unsigned)w);}
    rt_log("native rewards: role %u records as loaded: record 0 level %u experience %u; experience sum of %u records %llu; record 0 hash %08x; words +2e8..+306:%s",
        local_role(),level,exp,read,(unsigned long long)sum,hash,words);
}
static void after_values(int force) {
    uint64_t now=plat_now_ms();
    if(!pending || (!force && now-last_after_ms<1000))return;
    last_after_ms=now;pending=0;
    char text[512];size_t used=0;unsigned changed=0;text[0]=0;
    for(unsigned i=0;i<RECORDS;i++) {
        uint8_t level=0;uint32_t exp=0;
        if(!before[i].valid||!record_read(i,&level,&exp))continue;
        if(level==before[i].level&&exp==before[i].exp)continue;
        changed++;
        if(used<sizeof text-64)used+=(size_t)snprintf(text+used,sizeof text-used," %u: level %u -> %u experience %u -> %u;",
            i,before[i].level,level,before[i].exp,exp);
    }
    if(after_reports<96){after_reports++;
        whole_changes();
        rt_log("native rewards: role %u character records after the grant: %u changed%s (index: level and experience, read from the records the original wrote)",
            local_role(),changed,changed?text:" (none)");}
}
int xcx_native_rewards_session_check(Cpu *c) {
    if(!c)return 0;
    int site=xcx_native_rewards_session_site(MOD_MAIN_BASE,c->x[30]);
    if(!site){start_line();after_values(0);save_block_tick();return 0;}
    if(site==4){start_line();after_values(0);save_block_tick();}   /* this caller asks every update */
    unsigned role=local_role();
    if(!role || !xcx_native_passthrough())return 0;
    grants[site]++;
    if(site==4) {
        /* V250 (V249 automated runs: on both games the quest manager's gate
           0xcff68 asked this term at every update and the original answered
           "session ready", so the manager neither ran its update nor acted
           on a kill). 0xcff68 has two callers, the quest manager's update
           (0xd04d8) and its kill receiver (0xd591c); online the original
           leaves quests to the mission. In the shared world each game's own
           quest manager is to work on its own save as it does offline: same
           term, same answer as for the reward routines, for this one caller.
           The gate's other terms (game mode 1 or 2, world byte +0x11 bit 5,
           its delay counter) stay the original's. Nothing is sent or copied,
           no flag is written here. */
        if(grants[4]<=3 || !(grants[4]%1800))
            rt_log("native quest: role %u quest manager gate 0xcff68 asked the online-session term (call %u); answered \"no session\" (shared world adapter), the gate's other terms are the original's",role,grants[4]);
        c->x[0]=0;
        return 1;
    }
    if(site==3) {
        /* V244 (V243 automated runs: both games ran the original death
           handler, and the experience it passed on was 0, because the enemy
           record's base, +0x3cf4, was 0 on both). The original's enemy setup
           (0xfec5c) stores that base as table value x level factor, or 0
           while the online session is ready: a mission's enemies give no
           kill experience. In the shared world the session is always ready,
           so every enemy set up after the connection had base 0 (the one
           kill with experience 36, V241 run, was an enemy from before it).
           Same term, same answer as for the two routines: each game's
           original setup computes the base of its own actor from its own
           tables. Nothing is sent or copied. */
        if(grants[3]<=24 || !(grants[3]&255)) {
            float value;memcpy(&value,&c->v[8],4);
            rt_log("native rewards: role %u enemy setup 0xfec5c asked the online-session term (call %u): base experience %.1f; answered \"no session\" (shared world adapter), the original stores it",
                role,grants[3],(double)value);
        }
        c->x[0]=0;
        return 1;
    }
    if(grants[site]<=48 || !(grants[site]&63)) {
        if(site==1)rt_log("native rewards: role %u experience routine 0x6a9c0 asked the online-session term (call %u): experience %u enemy level %u participation %u; answered \"no session\" (shared world adapter), the original grants",
            role,grants[site],(unsigned)(uint32_t)c->x[22],(unsigned)(uint32_t)c->x[23],participation());
        else rt_log("native rewards: role %u class point routine 0x6b584 asked the online-session term (call %u): points %u participation %u; answered \"no session\" (shared world adapter), the original grants",
            role,grants[site],(unsigned)(uint32_t)c->x[19],participation());
    }
    if(site==1) {
        /* The values before this grant, for the "after" line. */
        if(pending)after_values(1);
        snapshot();
        if(before_dumps<8){before_dumps++;save_block_dump("before");}
        grant_ms=plat_now_ms();grant_stage=0;
        uint8_t level=0;uint32_t exp=0;
        if(grants[1]<=48 && record_read(0,&level,&exp))
            rt_log("native rewards: role %u character record 0 before the grant: level %u experience %u",role,level,exp);
    }
    c->x[0]=0;
    return 1;
}
int xcx_native_rewards_death_observe(Cpu *c) {
    unsigned role=local_role();
    if(!c || !role)return 0;
    deaths++;
    if(deaths>64 && (deaths&63))return 0;
    /* x19: the actor's state object; its cached actor pointer is at +0x10
       when resolved (0x1a4330). Read-only, values only. */
    uint64_t actor=u64at(c->x[19]+0x10);uint16_t b6=0,data=0;uint32_t d0=0;int have=0;
    if(pointer(actor))have=plat_mem_read(actor+0xb6,&b6,2)&&plat_mem_read(actor+0xd0,&d0,4)&&plat_mem_read(actor+0x28c,&data,2);
    rt_log("native rewards: role %u enemy death handler reward preamble (0x1a4204) %u: actor %llx %s data %u flags %08x battle-flag(+0xb6 bit 5) %s participation %u; the original grants only with the battle flag and participation",
        role,deaths,(unsigned long long)actor,have?"read":"not cached",(unsigned)data,d0,
        !have?"unknown":(b6&0x20)?"set":"clear",participation());
    if(have)rate_line("at the death handler",u64at(actor+0x200));
    return 0;
}
/* V242 readout (automated V241 run: at a kill the host's enemy published
   event 0x2e and 64 records 0x3c, its own actor ran case 0x2f; the guest ran
   neither reward line). Case 0x2e of the same switch acts only on an actor
   with +0xd0 bit 6. Which actor receives it on each game was never read. */
int xcx_native_rewards_final_observe(Cpu *c) {
    static unsigned finals;
    unsigned role=local_role();
    if(!c || !role)return 0;
    finals++;
    if(finals>64 && (finals&63))return 0;
    uint64_t actor=u64at(c->x[19]+0x10);uint16_t b6=0,data=0;uint32_t d0=0;int have=0;
    if(pointer(actor))have=plat_mem_read(actor+0xb6,&b6,2)&&plat_mem_read(actor+0xd0,&d0,4)&&plat_mem_read(actor+0x28c,&data,2);
    rt_log("native rewards: role %u event 0x2e case (0x1a4164) %u: actor %llx %s data %u flags %08x (bit 6 %s) battle-flag %s participation %u; read-only",
        role,finals,(unsigned long long)actor,have?"read":"not cached",(unsigned)data,d0,
        !have?"unknown":(d0&0x40)?"set":"clear",!have?"unknown":(b6&0x20)?"set":"clear",participation());
    return 0;
}
/* V243 readout. The experience the death handler passes on is
   0x1d328c(record) = base (+0x3cf4) x rate (+0x3cf8). The rate is only ever
   added to by 0x1d32a4, from three original sites (0x71420, 0x7346c: a kill
   on this game; 0x83c8c: event 0x2e on a copy). Automated runs gave 36 on
   one kill and 0 on another for the same enemy type. Which site adds what,
   on which game: values only. */
static void rate_line(const char *what,uint64_t record) {
    uint32_t base=0;float rate=0;uint16_t points=0;
    int have=pointer(record)&&plat_mem_read(record+0x3cf4,&base,4)&&plat_mem_read(record+0x3cf8,&rate,4)&&plat_mem_read(record+0x3cfc,&points,2);
    rt_log("native rewards: role %u %s: enemy record %llx %s base %u rate %.3f class points field %u",
        local_role(),what,(unsigned long long)record,have?"read":"unreadable",base,(double)rate,(unsigned)points);
}
int xcx_native_rewards_rate_observe(Cpu *c) {
    static unsigned rates;
    unsigned role=local_role();
    if(!c || !role)return 0;
    rates++;
    if(rates>96 && (rates&63))return 0;
    float add;memcpy(&add,&c->v[0],4);
    rt_log("native rewards: role %u experience rate add %u: record %llx add %.3f caller main+%llx",
        role,rates,(unsigned long long)c->x[0],(double)add,(unsigned long long)(c->x[30]-UINT64_C(0x7000000000)));
    rate_line("before that add",c->x[0]);
    return 0;
}
/* V250 readout: the quest manager's pass over its running quests (0xd0c30),
   which its update reaches only when the gate 0xcff68 answered 1. Read-only. */
int xcx_native_quest_update_observe(Cpu *c) {
    static unsigned n;unsigned role=local_role();
    if(!c || !role)return 0;
    n++;
    if(n<=3 || !(n%1800)) {
        uint32_t running=0;
        (void)plat_mem_read(c->x[0]+0x1b8,&running,4);
        rt_log("native quest: role %u quest manager pass over its running quests 0xd0c30 (%u): %u running, caller main+%llx; read-only",
            role,n,(unsigned)running,(unsigned long long)(c->x[30]-MOD_MAIN_BASE));
    }
    return 0;
}
/* V251 (experimental candidate; V250 stays as it is).
   The death handler (0x1a4204) makes the "enemy defeated" broadcast
   0xef690(enemy data id, 0, 0) only for an actor that is not a network copy:
   0x1a4248 loads the actor's flags (+0xd0) into w8 and 0x1a424c skips the
   broadcast when bit 6 is set. The broadcast is the only way the quest
   manager (0xd5c74), the two squad task receivers (0x16faa8, 0x17dd7c) and
   the segment receiver (0x400234) hear of a kill; V249 runs: a guest never
   makes it, because every shared enemy is a copy there. For a copy the
   original credits statistics and the enemy kind's defeat count by another
   way (0x83b5c, killer local), and its rewards in the part below this test;
   neither goes through the broadcast, so letting it happen doubles nothing.

   The adapter answers the copy test for this one branch: when the dying
   actor is a copy and this game is in the battle by the two original tests
   of the reward part that follows (battle flag +0xb6 bit 5, combat manager
   participation), bit 6 is cleared in the register the branch reads, and
   the original code makes its own broadcast, once, in this run of the
   handler. The actor is not written. A game that is not in the battle
   (host-only kill, the user's rule of 2026-11-22) gets no broadcast, as it
   gets no reward. No counter or flag is written here. */
int xcx_native_quest_copy_announce_allowed(uint32_t actor_flags,uint16_t battle_flags,unsigned participation) {
    return (actor_flags&0x40u) && (battle_flags&0x20u) && participation && participation!=0xffffffffu;
}
int xcx_native_quest_copy_announce(Cpu *c) {
    static unsigned n;unsigned role=local_role();
    if(!c || !role || !xcx_native_passthrough())return 0;
    uint64_t actor=c->x[0];uint16_t b6=0,data=0;
    uint32_t flags=(uint32_t)c->x[8];
    if(!(flags&0x40u))return 0;                       /* not a copy: the original decides */
    if(!pointer(actor) || !plat_mem_read(actor+0xb6,&b6,2) || !plat_mem_read(actor+0x28c,&data,2))return 0;
    unsigned part=participation();
    int allowed=xcx_native_quest_copy_announce_allowed(flags,b6,part);
    n++;
    if(n<=64 || !(n&63))
        rt_log("native quest: role %u copy death %u: enemy data %u battle-flag %s participation %u: %s",
            role,n,(unsigned)data,(b6&0x20)?"set":"clear",part,
            allowed?"this game is in the battle, the original makes its enemy-defeated broadcast (copy test answered for this branch)":
                    "this game is not in the battle, no broadcast (original copy test stands)");
    if(allowed)c->x[8]=(uint64_t)(flags&~0x40u);
    return 0;
}
/* V249 readouts for the quest investigation; read-only. */
int xcx_native_quest_broadcast_observe(Cpu *c) {
    static unsigned n;unsigned role=local_role();
    if(!c || !role)return 0;
    n++;
    if(n<=64 || !(n&63))
        rt_log("native quest: role %u enemy-defeated broadcast 0xef690 (%u): enemy data %u, caller main+%llx; read-only",
            role,n,(unsigned)(uint32_t)c->x[0],(unsigned long long)(c->x[30]-MOD_MAIN_BASE));
    return 0;
}
int xcx_native_quest_kill_observe(Cpu *c) {
    static unsigned n;unsigned role=local_role();
    if(!c || !role)return 0;
    n++;
    if(n<=64 || !(n&63))
        rt_log("native quest: role %u quest manager kill receiver 0xd58a0 (%u): enemy data %u; read-only",
            role,n,(unsigned)(uint32_t)c->x[0]);
    return 0;
}
int xcx_native_rewards_drop_observe(Cpu *c) {
    unsigned role=local_role();
    if(!c || !role)return 0;
    drops++;
    if(drops<=64 || !(drops&63))
        rt_log("native rewards: role %u drop event 0x72 raised by the death handler (%u); the original rolls the drop records locally",role,drops);
    after_values(1);
    return 0;
}
