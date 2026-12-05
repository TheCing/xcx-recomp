#include "coop_native_environment.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
/* The game clock's minute of the day (object *(0x1d56048), float +0x30,
   behind its "constructed" byte at *(0x1d56040), as 0x1e7e34 reads it). */
static int clock_minute(unsigned *minute) {
    uint64_t guard=0,object=0;uint8_t made=0;float clock=-1;
    if(!rd(MAIN(0x1d56040),&guard,8) || !rd(guard,&made,1) || !(made&1) ||
       !rd(MAIN(0x1d56048),&object,8) || (object&3) || !rd(object+0x30,&clock,4))return 0;
    int m=xcx_native_environment_minute(clock);
    if(m<0)return 0;
    *minute=(unsigned)m;return 1;
}
/* The weather manager and its current type (word at *(manager+0x18)+0xc). */
static int weather_type(uint64_t *manager_out,unsigned *type) {
    uint64_t manager=0,state=0;uint32_t value=0;
    if(!rd(MAIN(0x1df5970),&manager,8) || manager<0x10000 || (manager&7) ||
       !rd(manager+0x18,&state,8) || state<0x10000 || (state&7) || !rd(state+0xc,&value,4))return 0;
    if(manager_out)*manager_out=manager;
    *type=value;return 1;
}
static uint64_t call(Cpu *c,uint64_t fn,int n,uint64_t a,uint64_t b,uint64_t d,uint64_t e,uint64_t f) {
    Cpu saved=*c;
#if defined(__aarch64__)
    uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
    unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
    uint64_t result=rt_call(c,fn,n,a,b,d,e,f);*c=saved;
#if defined(__aarch64__)
    rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
    __builtin_ia32_ldmxcsr(mxcsr);
#endif
    return result;
}
void xcx_native_environment_tick(Cpu *c,XcxNativeSessionTransport *t,unsigned role,unsigned area_class) {
    if(!c || !t || !area_class)return;
    unsigned minute=0,type=0;uint64_t manager=0;
    int have_minute=clock_minute(&minute),have_weather=weather_type(&manager,&type);
    if(role==1) {
        static unsigned sent_minute=UINT32_MAX,sent_type=UINT32_MAX,reports;
        if(!have_minute || !have_weather || type>UINT16_MAX)return;
        if(!xcx_native_session_transport_set_environment(t,(uint16_t)minute,(uint16_t)type))return;
        /* logged when the weather changes or the clock jumps (not its ordinary advance) */
        if(type!=sent_type || sent_minute==UINT32_MAX || xcx_native_environment_time_differs(minute,sent_minute)) {
            if(reports<64){reports++;rt_log("native environment: host state for the guest: time %02u:%02u, weather type %u",minute/60,minute%60,type);}
        }
        sent_minute=minute;sent_type=type;
        return;
    }
    if(role!=2)return;
    uint16_t host_minute=0,host_type=0;
    if(!xcx_native_session_transport_remote_environment(t,&host_minute,&host_type))return;
    uint64_t now=plat_now_ms();
    static uint64_t time_ms,weather_ms;static unsigned time_reports,weather_reports;
    if(have_minute && xcx_native_environment_time_differs(host_minute,minute) && now-time_ms>=XCX_ENVIRONMENT_RETRY_MS &&
       rt_dispatch_lookup(MAIN(0xed8b0))) {
        time_ms=now;
        /* as the original's handler of message 0xd does (0x442708..0x442714) */
        (void)call(c,MAIN(0xed8b0),3,host_minute/60,host_minute%60,0,0,0);
        unsigned after=0;int ok=clock_minute(&after);
        if(time_reports<64){time_reports++;
            rt_log("native environment: guest clock %02u:%02u set to the host's %02u:%02u by the original set-time routine 0xed8b0; now %02u:%02u%s",
                minute/60,minute%60,host_minute/60,host_minute%60,ok?after/60:99,ok?after%60:99,
                ok && !xcx_native_environment_time_differs(host_minute,after)?"":" (not taken)");}
    }
    if(have_weather && xcx_native_environment_weather_differs(host_type,type) && now-weather_ms>=XCX_ENVIRONMENT_RETRY_MS &&
       rt_dispatch_lookup(MAIN(0xe4110))) {
        weather_ms=now;
        /* as the original's handler of message 0x28 does (0x442f64..0x442f78);
           0xe4110 reads only the type and the duration (0: at once) */
        (void)call(c,MAIN(0xe4110),5,manager,0,0,host_type,0);
        unsigned after=0;int ok=weather_type(NULL,&after);
        if(weather_reports<64){weather_reports++;
            rt_log("native environment: guest weather type %u set to the host's %u by the original routine 0xe4110; now %u%s",
                type,(unsigned)host_type,ok?after:0,ok && after==host_type?"":" (not taken)");}
    }
}
