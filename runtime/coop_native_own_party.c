#include "coop_native_own_party.h"
#include "coop_native_admission.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdio.h>
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))

static int rd(uint64_t p,void *out,size_t n) {
    return p>=0x10000 && p<RT_ADDRESS_LIMIT && n<=RT_ADDRESS_LIMIT-p && plat_mem_read(p,out,n);
}
static void hex(const unsigned char *bytes,char *text) {
    static const char digits[]="0123456789abcdef";unsigned n=0;
    for(unsigned i=0;i<XCX_OWN_PARTY_BYTES;i++) {
        text[n++]=digits[bytes[i]>>4];text[n++]=digits[bytes[i]&15];
        if(i%XCX_OWN_PARTY_ENTRY==XCX_OWN_PARTY_ENTRY-1)text[n++]=' ';
    }
    text[n]=0;
}
/* This game's party list in its save data (the list 0x34c570 rebuilds the party records from). */
static uint64_t list_address(void) {
    uint64_t holder=0,persistent=0;
    if(!rd(MAIN(0x1dc1408),&holder,8))return 0;
    persistent=holder;   /* 0x1dc1408 holds the save data object, as coop_native_session.c reads it */
    return persistent>=0x10000 && plat_mem_readable(persistent+0x1b5dc,XCX_OWN_PARTY_BYTES)?persistent+0x1b5dc:0;
}
void xcx_native_own_party_tick(unsigned role,int connected) {
    static unsigned char kept[XCX_OWN_PARTY_BYTES],seen[XCX_OWN_PARTY_BYTES];static int have,keep_original=-1;static unsigned lines;
    if(role!=1 && role!=2)return;
    if(keep_original<0){const char *v=cfg_get("XCX_NATIVE_OWN_PARTY");keep_original=v && !strcmp(v,"original");}
    uint64_t address=list_address();unsigned char now[XCX_OWN_PARTY_BYTES];
    if(!address || !rd(address,now,sizeof now))return;
    /* Which live party records are network copies (record mode 0x20 at record +0x12, records of 0xb0 bytes
       from +0x28 of the party table, as coop_native_companions.c reads them). The merge uses the answer of the
       last update BEFORE the list changed: when the screen is left the original rebuilds the party records from
       the new list at once, so at the change itself the slot already reads "nobody" (V463 run: modes 05 00 0a 00
       at the change, and nothing was put back). */
    static int was_network[XCX_OWN_PARTY_SLOTS];
    int network[XCX_OWN_PARTY_SLOTS]={0};uint64_t characters=0;char modes[32]={0};
    if(rd(MAIN(0x1f90530),&characters,8) && characters)
        for(unsigned i=0;i<XCX_OWN_PARTY_SLOTS;i++){uint8_t mode=0;
            if(rd(characters+0x28+0xb0*i+0x12,&mode,1))network[i]=mode==0x20;
            snprintf(modes+3*i,4,"%02x ",mode);}
    if(have && !memcmp(now,seen,sizeof now)){memcpy(was_network,network,sizeof was_network);return;}
    char before[2*XCX_OWN_PARTY_BYTES+8]={0},after[2*XCX_OWN_PARTY_BYTES+8]={0};
    if(have)hex(seen,before);
    hex(now,after);
    unsigned restored=0;
    if(have && role==2 && connected && xcx_native_passthrough() && !keep_original) {
        unsigned char merged[XCX_OWN_PARTY_BYTES];
        restored=xcx_native_own_party_merge(now,kept,was_network,merged);
        if(restored){memcpy((void *)(uintptr_t)address,merged,sizeof merged);memcpy(now,merged,sizeof now);}
    }
    if(lines<40){lines++;char result[2*XCX_OWN_PARTY_BYTES+8]={0};hex(now,result);
        rt_log("native own party: role %u ms %llu this game's party list (save +0x1b5dc) %s: %s-> %s; live record modes now %s, network copies before the change %d%d%d%d; connected %d; %u slot(s) that hold the other game's members got their own entry back%s%s",
            role,(unsigned long long)plat_now_ms(),have?"changed":"first read",before,after,modes,was_network[0],was_network[1],was_network[2],was_network[3],connected,restored,restored?": ":"",restored?result:"");}
    memcpy(seen,now,sizeof seen);
    /* The remembered list follows every change: outside a session it is simply the list; in a session it is the
       merged list (the player's change in its own slots, its own members in the slots the host's members use). */
    memcpy(kept,now,sizeof kept);have=1;
    memcpy(was_network,network,sizeof was_network);
}
