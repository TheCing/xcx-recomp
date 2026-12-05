#include "coop_native_peer_fault_observe.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>

enum { SITES=14, PER_SITE=4, TOTAL=32 };
static atomic_flag busy=ATOMIC_FLAG_INIT;
static unsigned counts[2][SITES],totals[2];
static unsigned enabled(void) {
    const char *mode=cfg_get("XCX_COOP_MODE"),*combat=cfg_get("XCX_NATIVE_COMBAT"),
        *session=cfg_get("XCX_NATIVE_SESSION");
    if(!mode || strcmp(mode,"off") || !combat || strcmp(combat,"living") || !session)return 0;
    return !strcmp(session,"host")?1:!strcmp(session,"guest")?2:0;
}
static int observe(Cpu *c,unsigned index,unsigned site) {
    unsigned role=enabled();
    if(!role || !c || c!=kern_cpu() || !c->thread || index>=SITES ||
       c->x[8]<0x10090 || c->x[8]>=RT_ADDRESS_LIMIT || (c->x[9]&255)!=1)return 0;
    if(atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return 0;
    if(counts[role-1][index]<PER_SITE && totals[role-1]<TOTAL) {
        counts[role-1][index]++;totals[role-1]++;
        rt_log("native peer fault writer: ms %llu role %u site %06x sample %u total %u destination %llx peer-register %llx value %02x caller %llx x0 %llx x1 %llx x2 %llx x10 %llx x19 %llx x20 %llx x21 %llx x22 %llx x29 %llx sp %llx; before original exclusive byte write, registers only, no verified peer ownership or cause claim",
            (unsigned long long)plat_now_ms(),role,site,counts[role-1][index],totals[role-1],
            (unsigned long long)c->x[8],(unsigned long long)(c->x[8]-0x90),(unsigned)(c->x[9]&255),
            (unsigned long long)c->x[30],(unsigned long long)c->x[0],(unsigned long long)c->x[1],
            (unsigned long long)c->x[2],(unsigned long long)c->x[10],(unsigned long long)c->x[19],
            (unsigned long long)c->x[20],(unsigned long long)c->x[21],(unsigned long long)c->x[22],
            (unsigned long long)c->x[29],(unsigned long long)c->sp);
    }
    atomic_flag_clear_explicit(&busy,memory_order_release);return 0;
}
#define SITE(index,offset) int xcx_native_peer_fault_##offset##_observe(Cpu *c){return observe(c,index,0x##offset);}
SITE(0,bafcc0)
SITE(1,bafd30)
SITE(2,bafd80)
SITE(3,bb05f0)
SITE(4,bea120)
SITE(5,bea710)
SITE(6,beb000)
SITE(7,beb3f0)
SITE(8,beb650)
SITE(9,c04340)
SITE(10,c04440)
SITE(11,c04490)
SITE(12,c044e0)
SITE(13,c076b0)
#undef SITE
