#include "coop_native_enemy_terminal_snapshot.h"
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#include <string.h>

#define MAIN UINT64_C(0x7000000000)
static int pointer(uint64_t p,size_t size) {
    return p>=0x10000 && !(p&7) && p<UINT64_C(0x8000000000) &&
        size<=UINT64_C(0x8000000000)-p;
}
static uint32_t u32(const unsigned char *p){uint32_t n;memcpy(&n,p,4);return n;}
static uint64_t u64(const unsigned char *p){uint64_t n;memcpy(&n,p,8);return n;}
static int values(const XcxNativeEnemyTerminalTicket *t) {
    const unsigned char *v=t->values;
    if(u64(v)!=1 || u32(v+8)!=t->token || u32(v+12)!=1 ||
       u32(v+16)!=t->map || u32(v+40)!=100 ||
       v[68] || v[69] || (uint16_t)(v[70]|v[71]<<8)!=xcx_native_enemy_spec_data() || v[72] || v[73] ||
       v[74]!=xcx_native_enemy_spec_level() ||
       v[76]!=1 || u32(v+80) || !xcx_native_enemy_spec_parts_ok(u64(v+148)) || v[156]!=1 || u64(v+164) ||
       v[172]!=1 || u32(v+176)!=(uint32_t)xcx_native_enemy_spec_full_state() || v[180])return 0;
    for(unsigned i=0;i<(unsigned)u64(v+148);i++)if(t->part_maximum[i]<=0 ||
        t->part_maximum[i]>xcx_native_enemy_spec_max_hp() || u32(v+84+4*i)>(uint32_t)t->part_maximum[i])return 0;
    return 1;
}
static int sample(const XcxNativeEnemyTerminalTicket *t,XcxNativeEnemyTerminalRead read,
    XcxNativeEnemyTerminalSnapshot *s,const char **why) {
    unsigned char header[0x68];uint64_t owner[3],record_owner[3],nested;
    *why="terminal retained control/header";
    if(!read(t->control,owner,sizeof owner) || owner[0]!=MAIN+0x1c56aa8 ||
       owner[1]>0x100000 || owner[2]>0x100000 ||
       !read(t->object,header,sizeof header) || u64(header)!=MAIN+0x1c557f8 ||
       u64(header+8)!=t->object || u64(header+0x10)!=t->control ||
       u64(header+0x20)!=t->native_id || u64(header+0x28)!=t->owner_peer ||
       header[0x30] || header[0x48]>1 || u32(header+0x60)!=t->token ||
       header[0x64]!=1 || header[0x65])return 0;
    s->control_vtable=owner[0];s->strong=owner[1];s->weak=owner[2];
    s->object=t->object;s->control=t->control;s->native_id=t->native_id;s->owner_peer=t->owner_peer;
    s->manager=u64(header+0x18);s->record=u64(header+0x38);s->record_control=u64(header+0x40);
    s->ready=header[0x48];s->token=t->token;s->map=t->map;s->phase=t->phase;
    *why="terminal registration shape";
    if(t->phase==XCX_NATIVE_ENEMY_TERMINAL_REGISTERED) {
        if(s->manager!=t->manager || s->record!=t->record || s->record_control!=t->record_control ||
           !read(t->record_control,record_owner,sizeof record_owner) || record_owner[0]!=MAIN+0x1ca1fc8 ||
           record_owner[1]>0x100000 || record_owner[2]>0x100000 ||
           !read(t->record,s->record_prefix,sizeof s->record_prefix) ||
           u64(s->record_prefix)!=t->native_id || s->record_prefix[8]!=4 || s->record_prefix[9] ||
           (s->record_prefix[12]&2))return 0;
        s->record_strong=record_owner[1];s->record_weak=record_owner[2];
    } else if(s->manager || s->record || s->record_control)return 0;
    *why="terminal exact property values";
    static const unsigned offsets[11]={0x58,0xa8,0xe8,0x138,0x180,0x1c0,0x218,0x260,0x2f0,0x340,0x388};
    static const unsigned lengths[11]={16,4,12,8,4,24,8,80,16,8,1};
    unsigned offset=0;
    if(!read(t->object+0x1740,&nested,8)||nested)return 0;
    for(unsigned i=0;i<11;i++) {
        if(!read(t->object+offsets[i],s->values+offset,lengths[i]))return 0;
        offset+=lengths[i];
    }
    return !memcmp(s->values,t->values,sizeof s->values);
}
int xcx_native_enemy_terminal_snapshot(const XcxNativeEnemyTerminalTicket *t,
    XcxNativeEnemyTerminalRead read,XcxNativeEnemyTerminalSnapshot *out,const char **why) {
    const char *reason="terminal snapshot disabled/arguments";
    if(why)*why=reason;
    if(out)memset(out,0,sizeof *out);
    if(!t||!out||!read||t->enabled!=1||
       (t->phase!=XCX_NATIVE_ENEMY_TERMINAL_REGISTERED&&t->phase!=XCX_NATIVE_ENEMY_TERMINAL_DETACHED)||
       !pointer(t->control,0x17b0)||t->object!=t->control+0x20||
       !pointer(t->manager,8)||!pointer(t->record_control,0x58)||t->record!=t->record_control+0x20||
       !t->native_id||!t->owner_peer||t->owner_peer>UINT16_MAX||
       t->native_id>>48!=t->owner_peer||!t->token||t->token>0x7ffff||t->map>UINT16_MAX||!values(t))return 0;
    XcxNativeEnemyTerminalSnapshot first={0},again={0};
    if(!sample(t,read,&first,&reason)||!sample(t,read,&again,&reason)) {
        if(why)*why=reason;return 0;
    }
    if(memcmp(&first,&again,sizeof first)) {
        if(why)*why="terminal snapshot changed";return 0;
    }
    *out=first;if(why)*why="terminal retained snapshot only";return 1;
}
