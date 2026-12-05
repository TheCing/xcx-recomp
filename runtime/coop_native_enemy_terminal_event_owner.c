#include "coop_native_enemy_terminal_event_owner.h"
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#include <string.h>
#define MAIN UINT64_C(0x7000000000)
#define LIMIT UINT64_C(0x8000000000)
#define STRIDE UINT64_C(0x20830)
static uint16_t u16(const unsigned char*p){uint16_t n;memcpy(&n,p,2);return n;}
static uint32_t u32(const unsigned char*p){uint32_t n;memcpy(&n,p,4);return n;}
static uint64_t u64(const unsigned char*p){uint64_t n;memcpy(&n,p,8);return n;}
static int ptr(uint64_t p,size_t n){return p>=0x10000&&!(p&7)&&p<LIMIT&&n<=LIMIT-p;}
static int rd(XcxNativeEnemyTerminalRead r,uint64_t p,void*v,size_t n){
    return p>=0x10000&&p<LIMIT&&n<=LIMIT-p&&r(p,v,n);
}
static int scalar(XcxNativeEnemyTerminalRead r,uint64_t p,uint64_t*v){return rd(r,p,v,8);}
static int component(XcxNativeEnemyTerminalRead r,uint64_t p,uint64_t vt,
    uint32_t h,uint64_t a,unsigned char out[24]){
    return ptr(p,24)&&rd(r,p,out,24)&&u64(out)==MAIN+vt&&u32(out+8)==h&&u64(out+16)==a;
}
static int queue(XcxNativeEnemyTerminalEventSample*s){
    const unsigned char*q=s->queue;unsigned at=q[25],last=0,count=0;
    unsigned active=u32(q+0x10a8),free=u32(q+0x10a4);unsigned char seen[129]={0};
    if(active>128||free>128||active+free!=128||!free||q[24]||q[0x1020])return 0;
    while(at){
        if(at>128||seen[at]||++count>active)return 0;
        seen[at]=1;const unsigned char*n=q+32*at;
        if(n[24]!=at||n[26]!=last||u32(n)==0x2f)return 0;
        last=at;at=n[25];
    }
    if(count!=active||last!=q[26])return 0;
    for(unsigned i=1;i<=free;i++){
        at=q[0x1020+i];if(!at||at>128||seen[at])return 0;seen[at]=1;
    }
    for(unsigned i=1;i<=128;i++)if(!seen[i])return 0;
    s->active=active;s->free=free;return 1;
}
static int source(const XcxNativeEnemyTerminalEventTicket*t,const unsigned char*f,
    XcxNativeEnemyTerminalRead r,XcxNativeEnemyTerminalEventSample*s,const char**why){
    *why="terminal native source pool";uint64_t global;unsigned char mode;
    if(!scalar(r,MAIN+0x1dfc980,&global)||global!=t->source_pool||
       !rd(r,t->controller+0x10e9,&mode,1)||mode||
       !rd(r,t->source_pool,s->source_pool,sizeof s->source_pool))return 0;
    const unsigned char*p=s->source_pool;uint64_t base=u64(p+0xe0);
    if(u64(p)!=MAIN+0x1c565f0||u64(p+0x10)!=t->controller||p[0x98]>1||
       u64(p+0xc8)!=MAIN+0x1c56650||u32(p+0xe8)!=1||u32(p+0xf0)!=5||
       !ptr(base,5*STRIDE+4)||u64(p+0xd0)!=base||u64(p+0xd8)!=base+5*STRIDE||
       !rd(r,base+5*STRIDE,&s->source_used,4)||(s->source_used&~31u))return 0;
    unsigned used=0;for(unsigned i=0;i<5;i++)used+=(s->source_used>>i)&1;
    if(!used||used!=u32(p+0xec)||used!=u64(p+0x30))return 0;
    *why="terminal native source tree";
    uint64_t node=u64(p+0x20),parent=t->source_pool+0x20,lower=0,upper=UINT64_MAX;
    unsigned selected=5;
    while(node){
        if(s->source_walked>=used||!ptr(node,0x30))return 0;
        for(unsigned i=0;i<s->source_walked;i++)if(s->source_path[i]==node)return 0;
        unsigned i=s->source_walked++;s->source_path[i]=node;
        unsigned char*n=s->source_nodes[i];
        if(!rd(r,node,n,0x30)||u64(n+0x10)!=parent)return 0;
        uint64_t key=u64(n+0x20);if(key<lower||key>upper)return 0;parent=node;
        if(key>=UINT64_MAX-1){selected=i;upper=key-1;node=u64(n);}
        else{lower=key+1;node=u64(n+8);}
    }
    if(selected==5||u64(s->source_nodes[selected]+0x20)!=UINT64_MAX-1)return 0;
    s->source_value=u64(s->source_nodes[selected]+0x28);
    uint64_t v=s->source_value;
    *why="terminal native source allocation";
    if(v<base||v-base>=5*STRIDE||(v-base)%STRIDE||
       !(s->source_used&(1u<<((v-base)/STRIDE)))||
       !rd(r,v,s->source_slots,sizeof s->source_slots)||
       !scalar(r,v+0x800,&s->source_count)||!scalar(r,v+0x808,&s->source_head)||
       !s->source_count||s->source_count>2||s->source_head>=256||
       !rd(r,v+0x10810,s->source_rings,16)||!rd(r,v+0x20820,s->source_rings+2,16)||
       s->source_rings[0]>8192||s->source_rings[1]>=8192||
       s->source_rings[2]>8192||s->source_rings[3]>=8192)return 0;
    for(unsigned i=0;i<256;i++){
        unsigned distance=(i+256-(unsigned)s->source_head)&255;
        if(distance<s->source_count?!ptr(s->source_slots[i],0x30):s->source_slots[i]!=0)return 0;
        if(distance<s->source_count)for(unsigned j=0;j<i;j++)
            if(s->source_slots[j]==s->source_slots[i])return 0;
    }
    s->source_object=s->source_slots[s->source_head];
    *why="terminal exact native source head";
    if(s->source_object!=t->source_object||!rd(r,s->source_object,s->source_header,0x30))return 0;
    const unsigned char*h=s->source_header;
    s->source_buffer=u64(h+0x28);s->source_size=u32(h+0x24);s->source_offset=t->source_offset;
    if(u64(h)!=MAIN+0x1c56610||u32(h+8)!=1||u64(h+0x10)||
       u64(h+0x18)!=UINT64_MAX-1||u32(h+0x20)!=1||
       s->source_buffer!=t->source_buffer||!ptr(s->source_buffer,s->source_size)||
       s->source_size<48||s->source_size>512||
       !rd(r,s->source_buffer,s->source_bytes,s->source_size))return 0;
    const unsigned char*b=s->source_bytes;
    if(u32(b)!=s->source_size||u32(b+4)||u64(b+8)!=4)return 0;
    *why="terminal native source record bytes";
    unsigned offset=16,records=0,matches=0,terminals=0;
    while(offset<s->source_size){
        if(++records>62||s->source_size-offset<8)return 0;
        uint32_t header=u32(b+offset);unsigned payload=((header>>8)&255u)*8u;
        if(payload>s->source_size-offset-8)return 0;
        if(header==0x20302&&u16(b+offset+16)==0x2f){
            terminals++;
            if(offset==t->source_offset&&!memcmp(b+offset,f+24,32))matches++;
        }
        offset+=8+payload;
    }
    return offset==s->source_size&&terminals==1&&matches==1;
}
static int sample(const XcxNativeCombatContext*c,const XcxNativeEnemyTerminalEventTicket*t,
    const unsigned char*f,XcxNativeEnemyTerminalRead r,XcxNativeEnemyTerminalEventSample*s,const char**why){
    uint64_t vt,session,manager,peer;
    s->recipient=c->local_peer==2;s->registration=t->registration;
    s->controller=t->controller;s->session=t->session;s->manager=t->manager;
    s->actor=t->actor;s->object=t->object;s->control=t->control;s->native_id=t->native_id;
    s->handle=t->handle;s->token=t->token;s->map=t->map;
    *why="terminal current controller/session";
    if(!scalar(r,t->controller,&vt)||vt!=MAIN+0x1c56bc0||
       !scalar(r,t->controller+0x18,&session)||session!=t->session||
       !scalar(r,t->session+0x78,&manager)||manager!=t->manager||
       !scalar(r,t->manager,&vt)||vt!=MAIN+0x1ca1e68||
       !scalar(r,t->manager+0x38,&peer)||peer!=c->local_peer)return 0;
    *why="terminal current actor generation";
    uint64_t slot=MAIN+0x1dc1868+(uint64_t)((t->handle>>19)&0xfff)*24+
        (t->handle&0x80000000u?0x1a028:0);
    if(!rd(r,MAIN+0x1df58c0,&s->registry_ready,1)||!(s->registry_ready&1)||
       !rd(r,slot+0x20,&s->generation,4)||s->generation!=(t->handle&0x7ffff)||
       !scalar(r,slot+0x10,&s->registry_actor)||s->registry_actor!=t->actor)return 0;
    *why="terminal current actor identity";uint32_t self;uint16_t species;uint8_t type,cleanup;
    if(!rd(r,t->actor,s->actor_header,sizeof s->actor_header)||u64(s->actor_header)!=MAIN+0x1c33200||
       !rd(r,t->actor+0xb4,&type,1)||type!=5||!rd(r,t->actor+0x130,&self,4)||self!=t->handle||
       !rd(r,t->actor+0x28c,&species,2)||species!=xcx_native_enemy_spec_data()||!rd(r,t->actor+0xd0,&s->flags,4)||
       !!(s->flags&0x40)!=s->recipient||(s->flags&(1u<<16))||
       !rd(r,t->actor+0xd6,&cleanup,1)||cleanup||
       !scalar(r,t->actor+0x1c8,&vt)||vt!=t->object||
       !scalar(r,t->actor+0x1d0,&vt)||vt!=t->control||
       !scalar(r,t->actor+0x1d8,&s->component)||
       !component(r,s->component,0x1c33958,t->handle,t->actor,s->component_header)||
       !scalar(r,t->actor+0x1e0,&s->kind)||
       !component(r,s->kind,0x1c2fe18,t->handle,t->actor,s->kind_header)||
       !scalar(r,t->actor+0x200,&s->battle)||!ptr(s->battle,0x258)||
       !rd(r,s->battle,s->battle_header,24)||u64(s->battle_header)!=MAIN+0x1c31748||
       u32(s->battle_header+8)!=t->handle||
       (u64(s->battle_header+16)&&u64(s->battle_header+16)!=t->actor)||
       !rd(r,s->battle+0x250,&s->hp,4)||!rd(r,s->battle+0x254,&s->max_hp,4)||
       s->max_hp!=xcx_native_enemy_spec_max_hp()||s->hp<0||s->hp>s->max_hp||(!s->recipient&&s->hp))return 0;
    *why="terminal typed object lifetime";
    if(!rd(r,t->control,s->control_header,24)||
       u64(s->control_header)!=MAIN+(s->recipient?0x1c56aa8:0x1c56410)||
       u64(s->control_header+8)>0x100000||u64(s->control_header+16)>0x100000||
       !rd(r,t->object,s->object_header,sizeof s->object_header))return 0;
    const unsigned char*o=s->object_header;
    if(u64(o)!=MAIN+0x1c557f8||u64(o+8)!=t->object||u64(o+0x10)!=t->control||
       u64(o+0x20)!=t->native_id||u64(o+0x28)!=1||o[0x30]!=!s->recipient||
       o[0x48]>1||u32(o+0x60)!=t->token||o[0x64]!=1||o[0x65]||
       !rd(r,t->object+0xa8,&s->map,4)||s->map!=t->map||
       !rd(r,t->object+0x260,&s->property_present,1)||s->property_present!=1||
       !rd(r,t->object+0x264,&s->property_hp,4)||s->property_hp<0||s->property_hp>s->max_hp)return 0;
    s->record=u64(o+0x38);s->record_control=u64(o+0x40);
    *why="terminal registration shape";
    if(t->registration==XCX_NATIVE_ENEMY_TERMINAL_REGISTERED){
        if(u64(o+0x18)!=t->manager+0x28||s->record!=t->record||s->record_control!=t->record_control||
           !rd(r,t->record_control,s->record_control_header,24)||
           u64(s->record_control_header)!=MAIN+0x1ca1fc8||
           u64(s->record_control_header+8)>0x100000||u64(s->record_control_header+16)>0x100000||
           !rd(r,t->record,s->record_header,16)||u64(s->record_header)!=t->native_id||
           s->record_header[8]!=4||s->record_header[9]||(s->record_header[12]&~2u))return 0;
    }else if(u64(o+0x18)||s->record||s->record_control)return 0;
    *why="terminal recipient latch/queue";
    if(!rd(r,s->kind+0x34,&s->kind_state,4)||
       !rd(r,s->kind+0x13b0,&s->terminal_latch,1)||s->terminal_latch>1)return 0;
    if(s->recipient){
        if(s->kind_state>2||s->terminal_latch||!rd(r,s->kind+0x38,s->queue,sizeof s->queue)||!queue(s))return 0;
    }else if(!source(t,f,r,s,why))return 0;
    return 1;
}
int xcx_native_enemy_terminal_event_owner_sample(const XcxNativeCombatContext*c,
    const void*bytes,size_t size,const XcxNativeEnemyTerminalEventTicket*t,
    XcxNativeEnemyTerminalRead read,XcxNativeEnemyTerminalEventSample*out,const char**why){
    const char*reason="terminal event disabled/arguments";if(why)*why=reason;if(out)memset(out,0,sizeof *out);
    if(!c||!t||!bytes||!read||!out||t->enabled!=1||t->caller_pin_held!=1||t->packet_events!=1||
       size!=XCX_TERMINAL_EVENT_FRAME||c->retained_queue||c->counter_prefix_count||
       c->sender_peer!=1||!((c->local_peer==1&&c->phase==XCX_NATIVE_COMBAT_SEND)||
       (c->local_peer==2&&(c->phase==XCX_NATIVE_COMBAT_RECEIVE||c->phase==XCX_NATIVE_COMBAT_PRE_DISPATCH)))||
       c->child!=t->child||c->child_control!=t->child_control||
       !ptr(t->child,8)||!ptr(t->child_control,24)||!ptr(t->controller,0x1100)||
       !ptr(t->session,0x80)||!ptr(t->manager,0x30)||!ptr(t->actor,0x290)||
       !ptr(t->control,0x17b0)||t->object!=t->control+0x20||
       !ptr(t->record_control,0x58)||t->record!=t->record_control+0x20||
       (t->native_id>>48)!=1||!(t->native_id&UINT64_C(0xffffffffffff))||
       !(t->handle&0x7ffff)||!t->token||t->token>0x7ffff||t->map>65535||
       (t->registration!=XCX_NATIVE_ENEMY_TERMINAL_REGISTERED&&t->registration!=XCX_NATIVE_ENEMY_TERMINAL_DETACHED)||
       (t->registration==XCX_NATIVE_ENEMY_TERMINAL_DETACHED&&
        (c->local_peer!=2||t->caller_detach_observed!=1)))return 0;
    const unsigned char*f=bytes;
    if(u64(f)||u32(f+8)!=48||u32(f+12)||u64(f+16)!=4||
       u32(f+24)!=0x20302||u64(f+32)!=t->native_id||u16(f+40)!=0x2f||u64(f+48)){
        if(why)*why="terminal event exact frame";return 0;
    }
    if(c->local_peer==1&&((t->handle&0x80000000u)||t->token!=(t->handle&0x7ffffu)||
       t->caller_source_lock_held!=1||!ptr(t->source_pool,0xf8)||
       !ptr(t->source_object,0x30)||!ptr(t->source_buffer,48)||t->source_offset<16||t->source_offset>480))return 0;
    XcxNativeEnemyTerminalEventSample a={0},b={0};
    if(!sample(c,t,f,read,&a,&reason)||!sample(c,t,f,read,&b,&reason)){
        if(why)*why=reason;return 0;
    }
    if(memcmp(&a,&b,sizeof a)){if(why)*why="terminal event owner changed";return 0;}
    *out=a;if(why)*why="terminal event prerequisite only";return 1;
}
