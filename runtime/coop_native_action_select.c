#include "coop_native_action_select.h"
#include <string.h>
#define XCX_NATIVE_ENEMY_SPEC_PURE
#include "coop_native_enemy_spec.h"
#undef XCX_NATIVE_ENEMY_SPEC_PURE
static uint16_t u16(const unsigned char *p){uint16_t v;memcpy(&v,p,2);return v;}
static uint32_t u32(const unsigned char *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint64_t u64(const unsigned char *p){uint64_t v;memcpy(&v,p,8);return v;}
static void put32(unsigned char *p,uint32_t v){memcpy(p,&v,4);}
static int held(const char **why,const char *s){if(why)*why=s;return 0;}
static int enemy_supported(const XcxNativeEnemyActionFrame *f,uint64_t player,uint64_t other){
    unsigned engage=0,reserve=0;uint64_t target=0;
    /* V199 (V198 manual: the guest's boss copy showed no attack animations):
       the milestone-1 rule below kept only the Tyrant bite's engagement and
       reservation values, so every other enemy attack stayed on the host.
       V264 (V262 manual, both players in Skells, affinity mission boss: the
       guest saw none of the boss's attacks, its copy's battle flag was clear
       at the death, and of the boss's records the guest received no target
       record at all; the boss attacked the host's Skell). The test kept here
       until then, "each target is one of the two players or none", drops an
       enemy's whole group of a batch when a target record names anything
       else, such as a Skell's object. In passthrough nothing is judged here:
       the records are the original's and the original receiver resolves
       their target. */
    if(xcx_native_enemy_action_open)return 1;
    for(unsigned i=0;i<f->count;i++){
        const XcxNativeEnemyActionEvent *e=&f->events[i];
        if(e->subtype==2){if(e->event!=0x14||e->parameter!=1||++engage>1)return 0;}
        else {
            if((e->target_id!=player&&e->target_id!=other)||(target&&target!=e->target_id))return 0;
            target=e->target_id;
            if(e->subtype==0x13&&(++reserve>1||e->state!=42||(e->arguments[0]!=1&&e->arguments[0]!=5)||
                e->arguments[1]!=100||e->arguments[2]||e->tag))return 0;
        }
    }
    return 1;
}
/* enemies[which] is the selected enemy; the other listed shared enemies are
   known owners whose records are left for their own selection. with_player
   adds the player group and the players' counters. One listed enemy with
   with_player is the original single-enemy selection. */
static int shared_enemy(const uint64_t *enemies,unsigned n,uint64_t id){
    for(unsigned i=0;i<n;i++)if(id&&enemies[i]==id)return 1;
    return 0;
}
static unsigned enemy_cap=XCX_NATIVE_ENEMY_ACTION_EVENTS;   /* V247: enemy records in the group being selected */
static unsigned enemy_skip;   /* V242: first record of the enemy group to select */
static int select_actions(const void *bytes,size_t size,uint64_t player,uint64_t other,const uint64_t *enemies,
    unsigned n,unsigned which,int with_player,int include_counters,XcxNativeActionSelection *out,const char **why){
    if(why)*why="unsupported native action selection";
    if(!out)return 0;memset(out,0,sizeof *out);
    /* V177: up to every shared enemy slot (V176 raised them to 32; this fixed
       16 refused every host action batch, so the guest saw no host attacks). */
    if(!enemies||!n||n>XCX_NATIVE_ENEMY_SLOTS||which>=n)return held(why,"native action selection bounds/owners");
    for(unsigned i=0;i<n;i++){
        if(!enemies[i]||enemies[i]==player||enemies[i]==other)return held(why,"native action selection bounds/owners");
        for(unsigned j=0;j<i;j++)if(enemies[i]==enemies[j])return held(why,"native action selection bounds/owners");
    }
    uint64_t enemy=enemies[which];
    if(!bytes||size<16||size>XCX_NATIVE_ACTION_SOURCE_MAX||!player||!other||!enemy||player==other||player==enemy||other==enemy)
        return held(why,"native action selection bounds/owners");
    const unsigned char *p=bytes;
    if(u32(p)!=size||u32(p+4)||u64(p+8)!=4)return held(why,"unsupported packed action batch");
    struct Group {unsigned size,count,bad;unsigned char bytes[XCX_NATIVE_ACTION_BUNDLE_MAX];} g[2]={{0}};
    struct Record {unsigned offset,size,owner;} records[XCX_NATIVE_ACTION_SOURCE_RECORDS];
    /* V242: this enemy's records of the batch, counted in order; a group
       holds XCX_NATIVE_ENEMY_ACTION_EVENTS of them starting at enemy_skip. */
    unsigned enemy_index=0,enemy_rest=0,enemy_taken=0;
    unsigned count=0,reservations=0,cancellations=0,counters=0,player_defeat=0;size_t offset=16;
    for(unsigned i=0;i<2;i++){g[i].size=24;memcpy(g[i].bytes+8,p,16);}
    while(offset<size){
        if(count==XCX_NATIVE_ACTION_SOURCE_RECORDS||size-offset<8)return held(why,"unsupported action framing");
        /* V183: the record length was also named n, shadowing the shared
           enemy count, so shared_enemy() below searched the enemy list with
           the record length (reading unset entries past the real count). */
        uint32_t h=u32(p+offset);unsigned len=((h>>8)&255u)*8u,subtype=h&255u,owner=0;
        if(len>size-offset-8)return held(why,"unsupported action framing");
        const unsigned char *body=p+offset+8;
        if(include_counters&&(h&0xff0000u)==0x20000u&&subtype==5){
            XcxNativeCombatCounterEvent event;
            if(!xcx_native_combat_counter_record_decode(p+offset,8+len,&event))
                return held(why,"unsupported owned combat counter group");
            /* Another shared enemy's counter, or the players' outside the
               player frame, travels in that frame instead. V183/V185 (V182
               manual): a counter of any other actor - the enemy that just
               died and is no longer shared - refused the whole batch, so the
               -1 for the guest's player that the same death produced never
               left the host and the guest's battle never ended. Such an actor
               does not exist on the guest; its counter is left behind like
               any other record of an unknown actor (the batch still goes). */
            int known=event.actor_id==player||event.actor_id==other||shared_enemy(enemies,n,event.actor_id);
            if(!known)owner=0;
            else if(event.actor_id==enemy||(with_player&&(event.actor_id==player||event.actor_id==other))){
                if(++counters>XCX_NATIVE_ACTION_BUNDLE_RECORDS)
                    return held(why,"selected native counter record limit");
                owner=XCX_NATIVE_ACTION_BUNDLE_COUNTER;
            }else owner=4;
        }
        if((h&0xff0000u)==0x20000u&&(subtype==2||subtype==3||subtype==0x13)){
            if(len<8)return held(why,"short native owned action record");
            uint64_t actor=u64(body);owner=actor==player?1:actor==enemy?2:shared_enemy(enemies,n,actor)?4:0;
            /* EXPERIMENT (relaxed): native records about the other player
               (V71 help-up) travel with this player's group. */
            if(!owner&&actor==other&&subtype!=0x13&&xcx_native_action_relaxed())owner=1;
            if(owner==2&&xcx_native_enemy_action_open){
                /* V242 (V241 manual: the enemy's death event still did not
                   reach the guest). At its death the original publishes one
                   batch with the death event 0x2f and dozens of further
                   records of the same enemy (V241 host: 1232 bytes, 0x2f then
                   37 times event 0x3c). One enemy group holds 8 records and
                   408 bytes, so that whole batch was refused ("no complete
                   supported native action group") and lost. The records now
                   leave in consecutive groups of 8, in their original order;
                   each call selects the group that starts at enemy_skip. */
                unsigned index=enemy_index++;
                if(index<enemy_skip)owner=6;                    /* in an earlier group */
                else if(index>=enemy_skip+enemy_cap){owner=6;enemy_rest++;}   /* in a later one */
                else enemy_taken++;
            }
            if(owner==4||owner==6){}
            else if(owner){
                if(owner==1&&actor==player&&subtype==2&&len>=10&&u16(body+8)==0x2f)player_defeat=1;
                struct Group *view=&g[owner-1];
                if(owner==2&&subtype==0x13)reservations++;
                if(owner==2&&h==0x20302&&u16(body+8)==0x7a&&!u64(body+16)&&!xcx_native_enemy_action_open){
                    cancellations++;owner=0; /* Explicitly deferred cancellation. */
                }else{
                    unsigned expected=subtype==2?0x20302:subtype==3?0x20203:0x20513;
                    if(h!=expected||8+len>sizeof view->bytes-view->size)view->bad=1;
                    else {memcpy(view->bytes+view->size,p+offset,8+len);view->size+=8+len;view->count++;}
                }
            }
        }
        records[count++]=(struct Record){(unsigned)offset,8+len,owner};offset+=8+len;
    }
    XcxNativeActionFrame pf;XcxNativeEnemyActionFrame ef;
    for(unsigned i=0;i<2;i++)put32(g[i].bytes+8,g[i].size-8);
    int keep_player=!g[0].bad&&xcx_native_action_frame_decode_any(g[0].bytes,g[0].size,&pf);
    unsigned player_limit=UINT32_MAX;
    if(!keep_player&&player_defeat&&!g[0].bad){
        /* Same rule as the guest drain: a complete defeat group followed by an
           unterminated fragment publishes the defeat group alone. */
        size_t trimmed=g[0].size;unsigned omitted=xcx_native_action_frame_trim_defeat_tail(g[0].bytes,&trimmed);
        if(omitted&&xcx_native_action_frame_decode(g[0].bytes,trimmed,&pf)){
            g[0].size=(unsigned)trimmed;player_limit=g[0].count-omitted;keep_player=1;
        }
    }
    if(keep_player)for(unsigned i=0;i<pf.count;i++)
        if(pf.events[i].subtype==3&&pf.events[i].target_id&&!shared_enemy(enemies,n,pf.events[i].target_id))keep_player=0;
    /* The drain clears the whole source after a successful selection. Keep an
       unsupported owned defeat pending instead of losing it with other groups. */
    if(player_defeat&&!keep_player&&with_player)return held(why,"unsupported owned player defeat group");
    if(!with_player)keep_player=0;
    int keep_enemy=(reservations<=1||xcx_native_enemy_action_open)&&!g[1].bad&&xcx_native_enemy_action_frame_decode(g[1].bytes,g[1].size,&ef)&&
        enemy_supported(&ef,player,other);
    if(!keep_player&&!keep_enemy&&!counters)return held(why,"no complete supported native action group");
    XcxNativeActionSelection selected={0};selected.size=24;memcpy(selected.bytes+8,p,16);
    selected.skipped_player=with_player&&(!keep_player&&(g[0].count||g[0].bad));
    selected.skipped_enemy=(!keep_enemy&&(g[1].count||g[1].bad));selected.omitted_cancellations=cancellations;
    for(unsigned i=0;i<count;i++){
        const struct Record *r=&records[i];
        if(r->owner==1&&keep_player&&!player_limit)continue;
        if((r->owner==1&&keep_player)||(r->owner==2&&keep_enemy)||r->owner==XCX_NATIVE_ACTION_BUNDLE_COUNTER){
            /* owner 4: another shared enemy's record, selected separately. */
            if(r->owner==1&&keep_player)player_limit--;
            if(selected.count==XCX_NATIVE_ACTION_BUNDLE_RECORDS)return held(why,"selected native action record limit");
            if(r->size>sizeof selected.bytes-selected.size)return held(why,"selected native action group too large");
            memcpy(selected.bytes+selected.size,p+r->offset,r->size);selected.size+=r->size;selected.count++;
        }
    }
    selected.player_events=keep_player?pf.count:0;selected.enemy_events=keep_enemy?ef.count:0;
    selected.counter_events=counters;selected.enemy_more=enemy_rest;selected.enemy_taken=enemy_taken;
    put32(selected.bytes+8,selected.size-8);*out=selected;if(why)*why=NULL;return 1;
}
int xcx_native_action_select(const void *bytes,size_t size,uint64_t player,uint64_t other,uint64_t enemy,
    XcxNativeActionSelection *out,const char **why){
    return select_actions(bytes,size,player,other,&enemy,1,0,1,0,out,why);
}
int xcx_native_action_select_counters(const void *bytes,size_t size,uint64_t player,uint64_t other,uint64_t enemy,
    XcxNativeActionSelection *out,const char **why){
    return select_actions(bytes,size,player,other,&enemy,1,0,1,1,out,why);
}
int xcx_native_action_select_shared(const void *bytes,size_t size,uint64_t player,uint64_t other,
    const uint64_t *enemies,unsigned count,unsigned which,int with_player,XcxNativeActionSelection *out,const char **why){
    /* V247 (automated V246 run native-auto-v246-20261122-085352: the guest
       ran the event 0x2e case and never the death handler; the host log has
       "action drain refused ... selected native action record limit" for the
       batch that held the death event 0x2f). That batch also held two
       records of the host's player, so the first group was 2 + 8 records and
       our bundle of 8 refused the whole batch; the next batch, 8 enemy
       records and 2 counters, went the same way. The limit is ours (bundle
       format). The enemy's share of the first group now shrinks until the
       group fits, and the rest follows in the further groups (V242), in the
       original order. */
    enemy_skip=0;int r=0;const char *reason=NULL;
    for(unsigned cap=XCX_NATIVE_ENEMY_ACTION_EVENTS;;cap--){
        enemy_cap=cap;reason=NULL;
        r=select_actions(bytes,size,player,other,enemies,count,which,with_player,1,out,&reason);
        if(r || !cap || !xcx_native_enemy_action_open || !reason ||
           (strcmp(reason,"selected native action record limit") && strcmp(reason,"selected native action group too large")))break;
    }
    enemy_cap=XCX_NATIVE_ENEMY_ACTION_EVENTS;
    if(why)*why=reason;
    return r;
}
/* V242: a later group of the same enemy's records in the same batch: its
   records from index `skip` on, without the players' group and without
   counters (those went with the first group). */
int xcx_native_action_select_shared_more(const void *bytes,size_t size,uint64_t player,uint64_t other,
    const uint64_t *enemies,unsigned count,unsigned which,unsigned skip,XcxNativeActionSelection *out,const char **why){
    enemy_skip=skip;
    int r=select_actions(bytes,size,player,other,enemies,count,which,0,0,out,why);
    enemy_skip=0;return r;
}
int xcx_native_action_select_actor(const void *bytes,size_t size,uint64_t actor,XcxNativeActionSelection *out,const char **why){
    if(why)*why="unsupported native action selection";
    if(!out)return 0;memset(out,0,sizeof *out);
    if(!bytes||size<16||size>XCX_NATIVE_ACTION_SOURCE_MAX||!actor)return held(why,"native action selection bounds/owners");
    const unsigned char *p=bytes;
    if(u32(p)!=size||u32(p+4)||u64(p+8)!=4)return held(why,"unsupported packed action batch");
    size_t offset=16;unsigned records=0,at=24;
    memcpy(out->bytes+8,p,16);
    while(offset<size){
        if(++records>XCX_NATIVE_ACTION_SOURCE_RECORDS||size-offset<8)return held(why,"unsupported action framing");
        uint32_t header=u32(p+offset);size_t body=((header>>8)&255u)*8u;
        if(body>size-offset-8)return held(why,"unsupported action framing");
        /* 0x20302 actor event (24-byte body) and 0x20203 target (16-byte body): the id leads both bodies. */
        if((header==0x20302||header==0x20203)&&u64(p+offset+8)==actor){
            if(out->count==XCX_NATIVE_ACTION_EVENTS||8+body>XCX_NATIVE_ACTION_FRAME_MAX-at)
                return held(why,"selected action batch too large");
            memcpy(out->bytes+at,p+offset,8+body);at+=(unsigned)(8+body);out->count++;
        }
        offset+=8+body;
    }
    if(!out->count)return held(why,"no record of this actor");
    put32(out->bytes+8,at-8);out->size=at;
    if(why)*why=NULL;
    return 1;
}
