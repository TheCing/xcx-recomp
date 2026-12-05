#include "coop_native_player_probe.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static unsigned enabled;
static atomic_flag busy=ATOMIC_FLAG_INIT;
static uint64_t last_ms,last_actor;
static int read_at(uint64_t a,void *p,size_t n) {
    return a>=0x10000 && a<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-a && plat_mem_read(a,p,n);
}
static uint64_t field(uint64_t p,unsigned off) {
    uint64_t v=0;
    if(p>=0x10000 && !(p&7) && p<RT_ADDRESS_LIMIT-0x10000)(void)read_at(p+off,&v,8);
    return v;
}
void xcx_native_player_probe_register(void) {
    const char *v=cfg_get("XCX_NATIVE_PLAYERS");
    enabled=v && !strcmp(v,"observe");
    if(enabled)rt_log("native player probe: read-only actor/context observations enabled");
}
void xcx_native_player_probe_actor(Cpu *c,uint64_t actor,float dt) {
    if(!enabled || !c || !actor || !isfinite(dt) || dt<=0 ||
       atomic_flag_test_and_set_explicit(&busy,memory_order_acquire))return;
    unsigned char party[0x54],again[0x54];uint32_t handle=0,self=0,flags=0;
    uint8_t type=0;uint16_t slot=UINT16_MAX;
    if(!read_at(MAIN(0x1df58d0),party,sizeof party) || party[0x15]!=1 || party[0x16]!=1 ||
       !read_at(actor+0x130,&self,4) || !read_at(actor+0xb4,&type,1) || type!=2 ||
       !read_at(actor+0xd0,&flags,4) || flags&((1u<<6)|(1u<<16)) ||
       !read_at(actor+0x28e,&slot,2))goto done;
    memcpy(&handle,party+0xc,4);if(handle!=self)goto done;
    uint64_t now=plat_now_ms();
    if(actor==last_actor && now>=last_ms && now-last_ms<5000)goto done;
    if(!read_at(MAIN(0x1df58d0),again,sizeof again) || memcmp(party,again,sizeof party))goto done;
    last_actor=actor;last_ms=now;
    uint64_t network=field(actor,0x1d8),owner=field(network,0x10),vt=field(network,0);
    uint32_t owner_handle=0;uint8_t gate=255,on=255;
    if(network) {
        (void)read_at(network+8,&owner_handle,4);
        (void)read_at(network+0x20,&gate,1);(void)read_at(network+0x60,&on,1);
    }
    rt_log("native player probe: ms %llu tid %u cpu %llx tls %llx actor %llx handle %x char-slot %u flags %x holder %llx/%llx network %llx vt %llx owner %llx/%x gate %u enabled %u",
        (unsigned long long)now,plat_thread_id(),(unsigned long long)(uintptr_t)c,(unsigned long long)c->tpidr,
        (unsigned long long)actor,handle,slot,flags,(unsigned long long)field(actor,0x1c8),
        (unsigned long long)field(actor,0x1d0),(unsigned long long)network,(unsigned long long)vt,
        (unsigned long long)owner,owner_handle,gate,on);
    uint64_t frames[12]={0},fp=c->x[29];
    for(unsigned i=0;i<12;i++) {
        uint64_t f[2];
        if((fp&7) || fp<c->sp || fp-c->sp>65536-16 || !read_at(fp,f,sizeof f))break;
        frames[i]=f[1];if(f[0]<=fp)break;fp=f[0];
    }
    rt_log("native player probe: sp %llx fp %llx lr %llx frames %llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx",
        (unsigned long long)c->sp,(unsigned long long)c->x[29],(unsigned long long)c->x[30],
        (unsigned long long)frames[0],(unsigned long long)frames[1],(unsigned long long)frames[2],
        (unsigned long long)frames[3],(unsigned long long)frames[4],(unsigned long long)frames[5],
        (unsigned long long)frames[6],(unsigned long long)frames[7],(unsigned long long)frames[8],
        (unsigned long long)frames[9],(unsigned long long)frames[10],(unsigned long long)frames[11]);
    uint64_t chars=field(MAIN(0x1f90530),0),persistent=field(MAIN(0x1dc1408),0);
    for(unsigned i=0;i<4;i++) {
        uint32_t member=0;uint8_t mode=255,tag=255;uint64_t saved=0;
        uint64_t record=chars?chars+0x28+0xb0*i:0,backing=field(record,8);
        memcpy(&member,party+0xc+0x14*i,4);
        if(record)(void)read_at(record+0x12,&mode,1);
        if(backing)(void)read_at(backing+0x78,&tag,1);
        if(persistent)(void)read_at(persistent+0x1b5dc+8*i,&saved,8);
        rt_log("native player probe: character %u manager %llx record %llx vt %llx backing %llx mode %u tag %u party-handle %x saved %llx",
            i,(unsigned long long)chars,(unsigned long long)record,(unsigned long long)field(record,0),
            (unsigned long long)backing,mode,tag,member,(unsigned long long)saved);
    }
done:atomic_flag_clear_explicit(&busy,memory_order_release);
}
