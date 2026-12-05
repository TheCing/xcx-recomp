#include "coop_native_enemy_terminal_binding.h"
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#include <string.h>
#define MAIN UINT64_C(0x7000000000)
#define LIMIT UINT64_C(0x8000000000)
static uint32_t u32(const unsigned char*p){uint32_t n;memcpy(&n,p,4);return n;}
static uint64_t u64(const unsigned char*p){uint64_t n;memcpy(&n,p,8);return n;}
static int ptr(uint64_t p,size_t n){return p>=0x10000&&!(p&7)&&p<LIMIT&&n<=LIMIT-p;}
static int rd(XcxNativeEnemyTerminalRead r,uint64_t p,void*v,size_t n){return p>=0x10000&&p<LIMIT&&n<=LIMIT-p&&r(p,v,n);}
static int scalar(XcxNativeEnemyTerminalRead r,uint64_t p,uint64_t*v){return rd(r,p,v,8);}
static int header(XcxNativeEnemyTerminalRead r,uint64_t p,uint64_t vt,uint32_t h,uint64_t a,int nullable){
    unsigned char b[24];return ptr(p,24)&&rd(r,p,b,24)&&u64(b)==MAIN+vt&&u32(b+8)==h&&
        (u64(b+16)==a||(nullable&&!u64(b+16)));
}
static int once(const XcxNativeEnemyTerminalBinding*t,XcxNativeEnemyTerminalRead r,XcxNativeEnemyTerminalBinding*s){
    *s=*t;uint64_t x,counts[3];uint32_t generation,self;uint16_t species;uint8_t ready,type,cleanup;
    uint64_t slot=MAIN+0x1dc1868+(uint64_t)((t->handle>>19)&0xfff)*24+(t->handle&0x80000000u?0x1a028:0);
    if(!scalar(r,t->controller,&x)||x!=MAIN+0x1c56bc0||!scalar(r,t->controller+0x18,&x)||x!=t->session||
       !scalar(r,t->session+0x78,&x)||x!=t->manager||!scalar(r,t->manager,&x)||x!=MAIN+0x1ca1e68||
       !scalar(r,t->manager+0x38,&x)||x!=t->role||!rd(r,MAIN+0x1df58c0,&ready,1)||!(ready&1)||
       !rd(r,slot+0x20,&generation,4)||generation!=(t->handle&0x7ffff)||
       !scalar(r,slot+0x10,&x)||x!=t->actor||!scalar(r,t->actor,&x)||x!=MAIN+0x1c33200||
       !rd(r,t->actor+0xb4,&type,1)||type!=5||!rd(r,t->actor+0x130,&self,4)||self!=t->handle||
       !rd(r,t->actor+0x28c,&species,2)||species!=xcx_native_enemy_spec_data()||!rd(r,t->actor+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=(t->role==2)||(s->flags&(1u<<16))||!rd(r,t->actor+0xd6,&cleanup,1)||(cleanup&6)||
       !scalar(r,t->actor+0x1c8,&x)||x!=t->object||!scalar(r,t->actor+0x1d0,&x)||x!=t->control||
       !scalar(r,t->actor+0x1d8,&x)||x!=t->component||!header(r,t->component,0x1c33958,t->handle,t->actor,0)||
       !scalar(r,t->actor+0x200,&x)||x!=t->battle||!header(r,t->battle,0x1c31748,t->handle,t->actor,1)||
       !rd(r,t->battle+0x250,&s->hp,4)||!rd(r,t->battle+0x254,&s->max_hp,4)||
       s->max_hp!=xcx_native_enemy_spec_max_hp()||s->hp<0||s->hp>s->max_hp||
       !rd(r,t->control,counts,24)||counts[0]!=MAIN+(t->role==1?0x1c56410:0x1c56aa8)||
       counts[1]>0x100000||counts[2]>0x100000||!rd(r,t->object,s->object_header,sizeof s->object_header))return 0;
    s->strong=counts[1];s->weak=counts[2];const unsigned char*o=s->object_header;
    s->record=u64(o+0x38);s->record_control=u64(o+0x40);
    if(u64(o)!=MAIN+0x1c557f8||u64(o+8)!=t->object||u64(o+0x10)!=t->control||
       u64(o+0x18)!=t->manager+0x28||u64(o+0x20)!=t->id||u64(o+0x28)!=1||
       o[0x30]!=(t->role==1)||o[0x48]>1||u32(o+0x60)!=t->token||o[0x64]!=1||o[0x65]||
       !rd(r,t->object+0xa8,&self,4)||self!=t->map||
       !ptr(s->record_control,0x58)||s->record!=s->record_control+0x20||
       !rd(r,s->record_control,s->record_control_header,24)||u64(s->record_control_header)!=MAIN+0x1ca1fc8||
       u64(s->record_control_header+8)>0x100000||u64(s->record_control_header+16)>0x100000||
       !rd(r,s->record,s->record_header,16)||u64(s->record_header)!=t->id||
       s->record_header[8]!=4||s->record_header[9]||(s->record_header[12]&~2u))return 0;
    return 1;
}
int xcx_native_enemy_terminal_binding_snapshot(const XcxNativeEnemyTerminalBinding*t,
    XcxNativeEnemyTerminalRead r,XcxNativeEnemyTerminalBinding*out){
    if(out)memset(out,0,sizeof *out);
    if(!t||!r||!out||(t->role!=1&&t->role!=2)||!t->owner_thread||!t->tls||!t->thread||
       !ptr(t->controller,0x20)||!ptr(t->session,0x80)||!ptr(t->manager,0x40)||
       !ptr(t->actor,0x290)||!ptr(t->component,24)||!ptr(t->battle,0x258)||
       !ptr(t->control,0x17b0)||t->object!=t->control+0x20||(t->id>>48)!=1||
       !(t->id&UINT64_C(0xffffffffffff))||!(t->handle&0x7ffff)||!t->token||t->token>0x7ffff||t->map>65535||
       (t->role==1&&((t->handle&0x80000000u)||t->token!=(t->handle&0x7ffff))))return 0;
    XcxNativeEnemyTerminalBinding a={0},b={0};
    if(!once(t,r,&a)||!once(t,r,&b)||memcmp(&a,&b,sizeof a))return 0;
    *out=a;return 1;
}
