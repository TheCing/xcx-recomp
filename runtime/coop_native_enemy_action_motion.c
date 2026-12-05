#include "coop_native_enemy_action_motion.h"
#include "cfg.h"
#include "coop_native_enemy_spec.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <string.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static int config(const char *k,const char *v){const char *p=cfg_get(k);return p&&!strcmp(p,v);}
static int span(uint64_t p,size_t n,unsigned align){return p>=0x10000&&p<RT_ADDRESS_LIMIT&&n<=RT_ADDRESS_LIMIT-p&&!(p&(align-1));}
static int rd(uint64_t p,void *v,size_t n){return span(p,n,1)&&plat_mem_read(p,v,n);}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static int32_t i32(const unsigned char *p){int32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static int held(const char **why,const char *s){if(why)*why=s;return 0;}
static int sorted(const unsigned char *p,unsigned n){
    for(unsigned i=1;i<n;i++){
        int32_t a=i32(p+(i-1)*8),b=i32(p+i*8);
        if(a>b||(a==b&&i32(p+(i-1)*8+4)>=i32(p+i*8+4)))return 0;
    }return 1;
}
/* Original30110/32cd0 lower_bound((signed tag,0)); no absent-index fallback. */
static int lookup(const unsigned char *p,unsigned n,int32_t tag){
    for(unsigned i=0;i<n;i++)if(i32(p+i*8)>tag||(i32(p+i*8)==tag&&i32(p+i*8+4)>=0))
        return i32(p+i*8)==tag?i32(p+i*8+4):-1;
    return -1;
}
static int once(const XcxNativeCombatContext *ctx,const XcxNativeEnemyActionOwnerSample *o,
    const XcxNativeEnemyActionFrame *f,XcxNativeEnemyActionMotionSample *s,const char **why){
    static const int32_t tags[XCX_ENEMY_MOTION_TAGS]={0x150,0x151,0x152,0x154,0x155,0x156,0x157,0x15c,0x15d,0x15e,0x160,0x161};
    uint64_t current;uint32_t count;unsigned engage=0,reserve=0;
    memset(s,0,sizeof *s);s->actor=o->enemy.actor;s->handle=o->enemy.handle;
    s->movement=o->movement;s->action=o->action;s->resource=o->resource;
    if(!f->count||f->count>8)return held(why,"enemy motion frame count");
    for(unsigned i=0;i<f->count;i++){
        const XcxNativeEnemyActionEvent *e=&f->events[i];
        if(e->actor_id!=o->enemy.id)return held(why,"enemy motion frame owner");
        if(e->subtype==2&&e->event==0x14&&e->parameter==1)engage++;
        else if(e->subtype==0x13){
            if(++reserve>1||e->state!=42||(e->arguments[0]!=1&&e->arguments[0]!=5))return held(why,"enemy motion reservation");
            s->preceding_engagement=engage==1;
        }else if(e->subtype!=3)return held(why,"enemy motion unsupported frame");
    }
    if(engage>1||reserve!=o->has_reserve)return held(why,"enemy motion owner/frame disagreement");
    if(!span(s->actor,0x200,8)||!rd(s->actor+0x1f8,&current,8)||current!=s->movement||
       !span(s->movement,0x28,8)||!rd(s->movement,s->movement_header,24)||
       u64(s->movement_header)!=MAIN(0x1c2edf0)||u32(s->movement_header+8)!=s->handle||u64(s->movement_header+16)!=s->actor||
       !rd(s->movement+0x20,&current,8)||current!=s->action||!span(s->action,0x28c0,8)||
       !rd(s->action,s->child_header,33)||u64(s->child_header)!=MAIN(0x1c343c0)||
       u64(s->child_header+0x18)!=s->resource||s->child_header[0x20]!=1)
        return held(why,"enemy motion current owner route");
    s->context=u64(s->child_header+8);
    if(!span(s->context,0x200,8)||!rd(s->context,s->context_header,12)||
       u64(s->context_header)!=MAIN(0x1c48f70)||!(s->references=u32(s->context_header+8))||s->references>INT32_MAX||
       !rd(s->context+0x1d0,s->vector_header,16))return held(why,"enemy motion reference context");
    s->vector_begin=u64(s->vector_header);s->vector_end=u64(s->vector_header+8);
    if(s->vector_end<s->vector_begin||s->vector_end-s->vector_begin>1024u*0xc0u||
       (s->vector_end-s->vector_begin)%0xc0u||
       ((s->vector_begin||s->vector_end)&&!span(s->vector_begin,(size_t)(s->vector_end-s->vector_begin),8)))
        return held(why,"enemy motion vector bounds");
    s->vector_count=(uint32_t)((s->vector_end-s->vector_begin)/0xc0u);
    if(!span(s->resource,0x1c60,8)||!rd(s->resource,s->resource_header,sizeof s->resource_header)||
       u64(s->resource_header)!=MAIN(0x1c24d78)||u64(s->resource_header+0x18)!=MAIN(0x1c24fc8)||
       !rd(s->resource+0x350,&s->values,8)||!rd(s->resource+0x398,&s->value_count,4)||
       !rd(s->resource+0x1c08,&s->bank0,8)||!rd(s->resource+0x1c40,&s->bank0_count,4)||
       !rd(s->resource+0x1c18,&s->bank2,8)||!rd(s->resource+0x1c48,&s->bank2_count,4))
        return held(why,"enemy motion initialized resource");
    if(!s->value_count||s->value_count>256||!s->bank0_count||s->bank0_count>256||!s->bank2_count||s->bank2_count>256||
       !span(s->values,24*s->value_count,8)||!span(s->bank0,8*s->bank0_count,4)||!span(s->bank2,8*s->bank2_count,4)||
       !rd(s->bank0,s->bank0_rows,8*s->bank0_count)||!rd(s->bank2,s->bank2_rows,8*s->bank2_count)||
       !sorted(s->bank0_rows,s->bank0_count)||!sorted(s->bank2_rows,s->bank2_count))
        return held(why,"enemy motion bank bounds/order");
    /* Milestone 1 (relaxed): the tags and bank2 command were captured from
       the default Tyrant's motion table. Another shared enemy may lack some;
       a missing tag is recorded as absent (zero row, index UINT32_MAX) and
       the recipient branch test below runs only when its four tags exist. */
    const char *admission=cfg_get("XCX_NATIVE_ADMISSION");
    int general=admission && (!strcmp(admission,"relaxed")||!strcmp(admission,"passthrough")) && !xcx_native_enemy_spec_default();
    unsigned present=0;
    for(unsigned i=0;i<XCX_ENEMY_MOTION_TAGS;i++){
        int index=lookup(s->bank0_rows,s->bank0_count,tags[i]);
        if(index<0||(unsigned)index>=s->value_count||!rd(s->values+24u*(unsigned)index,s->rows[i],24)){
            if(!general)return held(why,"enemy motion required native tag");
            memset(s->rows[i],0,sizeof s->rows[i]);s->indices[i]=UINT32_MAX;continue;
        }
        s->indices[i]=(unsigned)index;present|=1u<<i;
    }
    if(!general&&lookup(s->bank2_rows,s->bank2_count,4)!=9)return held(why,"enemy motion captured bank2 command");
    s->engaged=s->rows[3][16]&1;s->selector=u32(s->rows[0]+16);
    s->blocked=u32(s->rows[5]+16);s->optional_blocked=s->rows[6][16]&1;
    unsigned branch_tags=(1u<<0)|(1u<<3)|(1u<<5)|(1u<<6);
    if(reserve&&ctx->phase!=XCX_NATIVE_COMBAT_SEND&&(!general||(present&branch_tags)==branch_tags)&&
       ((!s->engaged&&!s->preceding_engagement)||s->selector||s->blocked||s->optional_blocked))
        return held(why,"enemy motion recipient initialization/branch");
    /* Recheck route/metadata in each sample, then compare two full samples. */
    if(!rd(s->resource+0x398,&count,4)||count!=s->value_count||!rd(s->action+0x18,&current,8)||current!=s->resource||
       !rd(s->action+8,&current,8)||current!=s->context||!rd(s->movement+0x20,&current,8)||current!=s->action||
       !rd(s->actor+0x1f8,&current,8)||current!=s->movement)return held(why,"enemy motion route changed");
    return 1;
}
int xcx_native_enemy_action_motion_sample(const XcxNativeCombatContext *ctx,
    const XcxNativeEnemyActionOwnerSample *o,const XcxNativeEnemyActionFrame *f,
    XcxNativeEnemyActionMotionSample *out,const char **why){
    if(why)*why="enemy motion prerequisites unavailable";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!config("XCX_NATIVE_ENEMY_ACTIONS","reserved")||!config("XCX_NATIVE_ACTIONS","basic")||
       !config("XCX_NATIVE_COMBAT","living")||!config("XCX_COOP_MODE","off"))return held(why,"enemy motion disabled");
    if(!ctx||!o||!f||ctx->retained_queue>1||
       !((ctx->phase==XCX_NATIVE_COMBAT_SEND&&ctx->local_peer==1&&ctx->sender_peer==1)||
         ((ctx->phase==XCX_NATIVE_COMBAT_RECEIVE||ctx->phase==XCX_NATIVE_COMBAT_PRE_DISPATCH)&&ctx->local_peer==2&&ctx->sender_peer==1&&!ctx->retained_queue)))
        return held(why,"enemy motion context");
    XcxNativeEnemyActionMotionSample a,b;
    if(!once(ctx,o,f,&a,why)||!once(ctx,o,f,&b,why))return 0;
    if(memcmp(&a,&b,sizeof a))return held(why,"enemy motion snapshot changed");
    *out=a;if(why)*why=NULL;return 1;
}
