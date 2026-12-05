#include "coop_native_field_gimmick.h"
#include "coop_native_admission.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static unsigned local_role(void) {
    const char *s=cfg_get("XCX_NATIVE_SESSION");
    return !s?0:!strcmp(s,"host")?1:!strcmp(s,"guest")?2:0;
}
static int shared(void) {
    static int on=-1;
    if(on<0){const char *v=cfg_get("XCX_NATIVE_GIMMICK_SHARE");on=!(v && !strcmp(v,"original"));}
    return on && local_role() && xcx_native_passthrough();
}
/* The gimmick's key: the first word of its data block (see the header). */
static int key_of(uint64_t gimmick,uint32_t *key) {
    uint64_t data=0;
    return rd(gimmick+0x70,&data,8) && rd(data,key,4);
}

static XcxGimmickRequest sent[XCX_GIMMICK_RECORDS];static unsigned sent_next;static uint16_t serial;   /* this game's own requests */
static XcxGimmickRequest pending[XCX_GIMMICK_RECORDS];static unsigned pending_count;                  /* the other game's, not applied yet */
static uint64_t sent_ms[XCX_GIMMICK_RECORDS],pending_ms[XCX_GIMMICK_RECORDS];
static uint16_t applied;static int applying,connected;static unsigned lines;

int xcx_native_field_gimmick_receive(Cpu *c) {
    if(!c || applying || !shared())return 0;
    uint32_t key=0;uint64_t message=c->x[1];
    if(!key_of(c->x[0],&key) || message>UINT16_MAX)return 0;
    serial=xcx_native_gimmick_next_serial(serial);
    sent[sent_next%XCX_GIMMICK_RECORDS]=(XcxGimmickRequest){serial,(uint16_t)message,key};sent_ms[sent_next%XCX_GIMMICK_RECORDS]=plat_now_ms();sent_next++;
    if(lines<60){lines++;
        rt_log("native field gimmick: role %u ms %llu this game's lift %llx (key %u) receives message %x from its own code (caller main+%llx); request %u is told to the other game%s",
            local_role(),(unsigned long long)plat_now_ms(),(unsigned long long)c->x[0],key,(unsigned)message,
            (unsigned long long)(c->x[30]>=MOD_MAIN_BASE?c->x[30]-MOD_MAIN_BASE:c->x[30]),serial,connected?"":" (not connected yet: sent when the session is up)");}
    return 0;
}
int xcx_native_field_gimmick_update(Cpu *c) {
    if(!c || !pending_count || applying)return 0;
    uint32_t key=0;uint64_t gimmick=c->x[0];
    if(!key_of(gimmick,&key))return 0;
    for(unsigned i=0;i<pending_count;i++) {
        if(pending[i].key!=key)continue;
        XcxGimmickRequest r=pending[i];
        memmove(pending+i,pending+i+1,(pending_count-i-1)*sizeof pending[0]);
        memmove(pending_ms+i,pending_ms+i+1,(pending_count-i-1)*sizeof pending_ms[0]);pending_count--;
        if(!rt_dispatch_lookup(MAIN(0x38f480)))return 0;
        uint64_t state=0;(void)rd(gimmick+0x138,&state,8);
        Cpu saved=*c;
#if defined(__aarch64__)
        uint64_t fpcr=rt_get_fpcr(),fpsr=rt_get_fpsr();
#else
        unsigned mxcsr=__builtin_ia32_stmxcsr();
#endif
        applying=1;
        (void)rt_call(c,MAIN(0x38f480),2,gimmick,(uint64_t)r.message);
        applying=0;
        *c=saved;
#if defined(__aarch64__)
        rt_set_fpcr(fpcr);rt_set_fpsr(fpsr);
#else
        __builtin_ia32_ldmxcsr(mxcsr);
#endif
        uint64_t after=0;(void)rd(gimmick+0x138,&after,8);
        if(lines<60){lines++;
            rt_log("native field gimmick: role %u ms %llu the other game's request %u (message %x) is given to this game's lift %llx (key %u) by the original receiver 0x38f480; state function main+%llx -> main+%llx",
                local_role(),(unsigned long long)plat_now_ms(),r.serial,r.message,(unsigned long long)gimmick,key,
                (unsigned long long)(state>=MOD_MAIN_BASE?state-MOD_MAIN_BASE:state),(unsigned long long)(after>=MOD_MAIN_BASE?after-MOD_MAIN_BASE:after));}
        return 0;   /* one request per update; the original update runs now */
    }
    return 0;
}
void xcx_native_field_gimmick_tick(XcxNativeSessionTransport *t,unsigned role) {
    if(!t || (role!=1 && role!=2) || !shared())return;
    connected=1;
    unsigned char bytes[XCX_GIMMICK_BYTES];
    uint64_t now=plat_now_ms();
    if(serial) {
        /* A request is an action of a moment: it is repeated for XCX_GIMMICK_REPEAT_MS and then leaves the
           repeated state, so a game that connects later is not told of a press that is over. */
        for(unsigned i=0;i<XCX_GIMMICK_RECORDS;i++) {
            if(sent[i].serial && !xcx_native_gimmick_current(now,sent_ms[i],XCX_GIMMICK_REPEAT_MS))sent[i].serial=0;
            xcx_native_gimmick_encode(&sent[i],bytes+i*XCX_GIMMICK_RECORD_BYTES);
        }
        (void)xcx_native_session_transport_set_gimmick(t,bytes);
    }
    /* A request whose lift object this game does not run (the player is elsewhere, the lift is not loaded) is
       dropped after XCX_GIMMICK_PENDING_MS: applied later, the lift would move when the player arrives. */
    for(unsigned i=0;i<pending_count;) {
        if(xcx_native_gimmick_current(now,pending_ms[i],XCX_GIMMICK_PENDING_MS)){i++;continue;}
        if(lines<60){lines++;rt_log("native field gimmick: role %u the request %u of the other game (lift key %u) is dropped: no lift object of that key was updated here",role,pending[i].serial,pending[i].key);}
        memmove(pending+i,pending+i+1,(pending_count-i-1)*sizeof pending[0]);
        memmove(pending_ms+i,pending_ms+i+1,(pending_count-i-1)*sizeof pending_ms[0]);pending_count--;
    }
    if(!xcx_native_session_transport_remote_gimmick(t,bytes))return;
    /* the records in the order of their serials (at most four), each applied once */
    for(unsigned pass=0;pass<XCX_GIMMICK_RECORDS;pass++) {
        XcxGimmickRequest best={0,0,0};
        for(unsigned i=0;i<XCX_GIMMICK_RECORDS;i++) {
            XcxGimmickRequest r;
            if(!xcx_native_gimmick_decode(bytes+i*XCX_GIMMICK_RECORD_BYTES,&r) || !xcx_native_gimmick_newer(r.serial,applied))continue;
            if(!best.serial || xcx_native_gimmick_newer(best.serial,r.serial))best=r;
        }
        if(!best.serial)break;
        applied=best.serial;
        if(pending_count==XCX_GIMMICK_RECORDS){memmove(pending,pending+1,(XCX_GIMMICK_RECORDS-1)*sizeof pending[0]);
            memmove(pending_ms,pending_ms+1,(XCX_GIMMICK_RECORDS-1)*sizeof pending_ms[0]);pending_count--;}
        pending_ms[pending_count]=now;pending[pending_count++]=best;
        if(lines<60){lines++;
            rt_log("native field gimmick: role %u ms %llu the other game's lift (key %u) received message %x there (request %u); waiting for this game's lift object of that key",
                role,(unsigned long long)plat_now_ms(),best.key,best.message,best.serial);}
    }
}
