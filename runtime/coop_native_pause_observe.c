#include "coop_native_pause_observe.h"
#include "cfg.h"
#include "coop_native_players.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Original pause manager (V112 research). f_70000f30e0(mask, on) keeps one
   u16 reference count per category at manager+8+2*bit (bits 0..19; the
   manager is *(MAIN+0x1d55608), MAIN+0x1dfb5c8): on increments each masked
   count and calls f_70000f2ee0(bit,1) on 0 -> 1; off decrements and calls
   f_70000f2ee0(bit,0) on 1 -> 0. Category 17 (+0x2a) is the counter the
   combat queue reads as "paused". f_70000f3308(mask) tests counts.

   This entry hook logs every call (mask, on, caller, counts before) so a
   run shows which categories opening the map or a menu raises. With the
   explicit developer option XCX_NATIVE_PAUSE_FILTER (hex category mask,
   relaxed admission only, unset by default) those categories are removed
   from the request before the original runs, symmetrically for on and off,
   so the local world keeps updating behind the menu as in an online game.
   Returns 0: the original always runs. */
#define MAIN(x) (MOD_MAIN_BASE+UINT64_C(x))
static unsigned reports;
static uint32_t filter_mask(void){
    static int read;static uint32_t mask;
    if(!read){
        const char *v=cfg_get("XCX_NATIVE_PAUSE_FILTER"),*mode=cfg_get("XCX_NATIVE_ADMISSION");
        if(v && *v && mode && (!strcmp(mode,"relaxed")||!strcmp(mode,"passthrough")))mask=(uint32_t)strtoul(v,NULL,16)&0xfffffu;
        read=1;
        if(mask)rt_log("native pause: co-op filter removes categories %05x from menu pause requests",mask);
    }
    return mask;
}
/* Filtered "on" requests still outstanding per category. An "off" is
   filtered only against one of these, so a pause raised before the session
   was live (boot, loading) is always released by the original. V112 filter
   run: filtering boot requests left both games on a black screen. */
static uint16_t filtered_on[20];
int xcx_native_pause_observe(Cpu *c){
    if(!c)return 0;
    uint32_t mask=(uint32_t)c->x[0],on=(uint32_t)c->x[1]&1;uint64_t lr=c->x[30];
    uint64_t manager=0;uint16_t counts[20]={0};
    int readable=plat_mem_read(MAIN(0x1d55608),&manager,8) && manager>=0x10000 &&
        plat_mem_read(manager+8,counts,sizeof counts);
    uint32_t filter=filter_mask(),removed=0;
    if(filter) {
        for(unsigned i=0;i<20;i++) {
            uint32_t bit=1u<<i;
            if(!(mask&bit) || !(filter&bit))continue;
            if(on) {
                /* Only while co-op gameplay is live: the local player is
                   bound and no reset or close is pending. */
                if(xcx_native_players_live() && filtered_on[i]<0xffff){filtered_on[i]++;removed|=bit;}
            } else if(filtered_on[i]) {filtered_on[i]--;removed|=bit;}
        }
    }
    uint32_t kept=mask&~removed;
    if(reports<400){
        reports++;
        char text[20*6+1];size_t at=0;
        for(unsigned i=0;i<20 && readable;i++)if(counts[i])at+=(size_t)snprintf(text+at,sizeof text-at,"%u:%u ",i,counts[i]);
        text[at]=0;
        rt_log("native pause: %s mask %05x caller %llx%s counts-before %s",on?"on ":"off",mask,
            (unsigned long long)(lr-MOD_MAIN_BASE),removed?" (co-op filter applied)":"",readable?(at?text:"none"):"unreadable");
    }
    if(removed)c->x[0]=kept;
    return 0;
}

/* Original pause profile request API (V115 research): f_700041e638(profile,
   mask, on) marks each masked category (bits 0..22) in the profile at
   profile+0x78 and adds +1/-1 to its pending delta at profile+0x90+4*bit.
   The UI manager update f_7000409ed4 applies the profile every frame through
   f_700041dd80 (UI manager+0x262b8), which moves each marked global pause
   count to its saved value plus the delta via f_70000f30e0 and waits for it.
   Opening the map requests categories 4..8,11,13..17,19 this way; the
   Start-menu overlay makes no request at all, so the world keeps running.

   This entry hook logs requests (first 400). With the explicit developer
   options XCX_NATIVE_MENU_UNPAUSE (hex category mask) and
   XCX_NATIVE_MENU_UNPAUSE_CALLERS (comma-separated hex caller offsets of
   the requesting call, i.e. the return address minus the main base), and
   relaxed admission, those categories are removed from requests made by
   those callers while co-op gameplay is live; an "off" is filtered only
   against an outstanding filtered "on". A removed category never enters
   the profile, so the apply step neither raises nor waits for it. Boot,
   loading, cutscenes and other callers are untouched. Returns 0. */
static unsigned request_reports;
static uint16_t menu_filtered_on[23];
static int menu_caller_listed(uint64_t caller){
    static int read;static unsigned count;static uint64_t callers[16];
    if(!read){
        read=1;const char *v=cfg_get("XCX_NATIVE_MENU_UNPAUSE_CALLERS");
        while(v && *v && count<16){
            char *end=NULL;unsigned long long x=strtoull(v,&end,16);
            if(end==v)break;callers[count++]=x;v=end;while(*v==',' || *v==' ')v++;
        }
    }
    for(unsigned i=0;i<count;i++)if(callers[i]==caller)return 1;
    return 0;
}
static uint32_t menu_unpause_mask(void){
    static int read;static uint32_t mask;
    if(!read){
        const char *v=cfg_get("XCX_NATIVE_MENU_UNPAUSE"),*mode=cfg_get("XCX_NATIVE_ADMISSION");
        if(v && *v && mode && (!strcmp(mode,"relaxed")||!strcmp(mode,"passthrough")))mask=(uint32_t)strtoul(v,NULL,16)&0x7fffffu;
        read=1;
        if(mask)rt_log("native pause: co-op menus keep categories %06x running for listed callers",mask);
    }
    return mask;
}
int xcx_native_pause_request_observe(Cpu *c){
    if(!c)return 0;
    uint32_t mask=(uint32_t)c->x[1]&0x7fffffu,on=(uint32_t)c->x[2]&1;
    uint64_t caller=c->x[30]-MOD_MAIN_BASE;
    uint32_t unpause=menu_unpause_mask(),removed=0;
    if(unpause && menu_caller_listed(caller)) {
        for(unsigned i=0;i<23;i++) {
            uint32_t bit=1u<<i;
            if(!(mask&bit) || !(unpause&bit))continue;
            if(on){if(xcx_native_players_live() && menu_filtered_on[i]<0xffff){menu_filtered_on[i]++;removed|=bit;}}
            else if(menu_filtered_on[i]){menu_filtered_on[i]--;removed|=bit;}
        }
    }
    if(request_reports<400){
        request_reports++;
        rt_log("native pause: request %s mask %06x caller %llx%s",on?"on ":"off",mask,(unsigned long long)caller,
            removed?" (co-op menu keeps world running)":"");
    }
    if(removed)c->x[1]=(c->x[1]&~UINT64_C(0x7fffff))|(mask&~removed);
    return 0;
}
