#include "coop_native_admission.h"
#include "coop_native_enemy_wire.h"
#include "coop_native_enemy_spec.h"
#include <string.h>
static int relaxed_wire(void){const char *v=cfg_get("XCX_NATIVE_ADMISSION");return v && (!strcmp(v,"relaxed")||!strcmp(v,"passthrough"));}
#include "coop_native_enemy_floor.h"
#include "coop_native_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_native_enemy_status22.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <math.h>
#include <string.h>

/* The default policy admits an undamaged Mesgen. Explicit living combat
   permits bounded reductions after initialization, never death or rewards. */
/* One accepted baseline per shared enemy slot (milestone 1 step 2). */
static XcxNativeEnemyBaseline baselines[XCX_NATIVE_ENEMY_SLOTS];
#define BASELINE (baselines[xcx_native_enemy_slot()])
/* Guest: the new host id a free slot was assigned to before its first
   baseline commits, so every admission stage of that carrier (and two new
   ids of the same data id) resolves to the same, distinct slot. */
static uint64_t claimed[XCX_NATIVE_ENEMY_SLOTS];
static unsigned status_reports;
static const char *refusal="enemy wire idle";
static const char *const record_keys[11]={
    "enemy record key0 values","enemy record key1 values","enemy record key2 values",
    "enemy record key3 values","enemy record key4 values","enemy record key5 values",
    "enemy record key6 values","enemy record key7 values","enemy record key8 values",
    "enemy record key9 values","enemy record key10 values"};
static int held(const char *reason) {refusal=reason;return 0;}
const char *xcx_native_enemy_wire_refusal(void) {return refusal;}
static const unsigned lengths[11]={16,4,12,8,4,24,8,80,16,8,1};
static const unsigned offsets[11]={0,16,20,32,40,44,68,76,156,172,180};
static uint16_t u16(const unsigned char *p) {return (uint16_t)(p[0]|(uint16_t)p[1]<<8);}
static uint32_t u32(const unsigned char *p) {return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t u64(const unsigned char *p) {return u32(p)|(uint64_t)u32(p+4)<<32;}
static int role(void) {
    const char *mode=cfg_get("XCX_NATIVE_ENEMIES");
    return !mode?0:!strcmp(mode,"spawn")?1:!strcmp(mode,"receive")?2:0;
}
static int living(void) {
    const char *mode=cfg_get("XCX_NATIVE_COMBAT");
    return mode && !strcmp(mode,"living");
}
int xcx_native_enemy_wire_enabled(void) {return role()!=0;}
void xcx_native_enemy_wire_reset(void) {
    memset(&BASELINE,0,sizeof BASELINE);claimed[xcx_native_enemy_slot()]=0;refusal="enemy wire reset after world rebind";
    /* Step 3: a natural slot takes the identity of its next enemy. */
    xcx_native_enemy_slot_bind_identity(0,0,0);
}
uint64_t xcx_native_enemy_wire_id(void) {
    if(role()==1) {XcxNativeEnemyWireSnapshot s;if(xcx_native_enemies_wire_snapshot(&s))return s.id;}
    return BASELINE.valid?BASELINE.native_id:0;
}
unsigned xcx_native_enemy_wire_ids(uint64_t ids[XCX_NATIVE_ENEMY_SLOTS]) {
    unsigned n=0,slots=xcx_native_enemy_slots();
    for(unsigned s=0;s<slots;s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        /* The bound id first (cheap; step 3 has up to 16 slots), else the
           single-enemy derivation (host snapshot / accepted baseline). */
        uint64_t id=xcx_native_enemy_spec_table.slot[s].id?xcx_native_enemy_spec_table.slot[s].id:
            BASELINE.valid?BASELINE.native_id:role()==1?xcx_native_enemy_wire_id():0;
        xcx_native_enemy_slot_select(previous);
        if(id)ids[n++]=id;
    }
    return n;
}
static uint16_t record_data(const XcxNativeJointPacket *joint,uint64_t id,uint8_t *level,uint32_t *scale) {
    for(unsigned i=0;joint && i<joint->enemy_record_count;i++) {
        const XcxNativeEnemyPropertyRecord *r=&joint->enemy_records[i];
        if(r->native_id==id && r->kind==3 && r->values[6] && r->values[4]){
            if(level)*level=r->values[6][6];
            if(scale)*scale=u32(r->values[4]);
            return u16(r->values[6]+2);
        }
    }
    return 0;
}
int xcx_native_enemy_wire_slot(uint64_t id,const XcxNativeJointPacket *joint) {
    unsigned slots=xcx_native_enemy_slots();
    if(!id)return -1;
    if(slots<=1)return 0; /* single enemy: the original one-slot rules */
    for(unsigned s=0;s<slots;s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        uint64_t known=xcx_native_enemy_wire_id();
        uint64_t guest=role()==2?xcx_native_enemy_receive_slot_id():0;
        xcx_native_enemy_slot_select(previous);
        if(known==id || guest==id || claimed[s]==id)return (int)s;
    }
    if(role()!=2)return -1;
    /* Guest: a new id takes a free slot configured for its data id. */
    uint8_t level=0;uint32_t scale=0;uint16_t data=record_data(joint,id,&level,&scale);
    if(!data)return -1;
    for(unsigned s=0;s<slots;s++) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        int natural=xcx_native_enemy_slot_natural();
        int free=!claimed[s] && !BASELINE.valid && !xcx_native_enemy_receive_slot_id() &&
            (natural?!xcx_native_enemy_spec_data():xcx_native_enemy_spec_data()==data);
        /* Step 3: a free natural slot takes the host enemy's data id and level. */
        if(free && natural){
            if(!level || level>99 || !scale || scale>1000){xcx_native_enemy_slot_select(previous);continue;}
            xcx_native_enemy_slot_bind_identity(data,level,scale);
        }
        xcx_native_enemy_slot_select(previous);
        if(free){claimed[s]=id;return (int)s;}
    }
    return -1;
}
static int flatten(const XcxNativeEnemyPropertyRecord *r,unsigned char values[XCX_NATIVE_ENEMY_VALUES]) {
    if(r->kind!=3 || r->key_mask!=0x7ff)return held("enemy initial full required");
    for(unsigned i=0;i<11;i++) {
        if(!r->values[i])return held(record_keys[i]);
        memcpy(values+offsets[i],r->values[i],lengths[i]);
    }
    return 1;
}
static int constructing(const unsigned char *v) {return u64(v)==UINT64_MAX;}
/* Native registration can publish its constructor before ordinary activation.
   Retain that object without creating an actor. Only the complete active
   three-part state authorizes the receiver's separate actor-creation step. */
static int bootstrap(const unsigned char *v,uint32_t map,int reductions) {
    int pending=constructing(v);
    if(!pending && u64(v)!=1)return held("enemy bootstrap key0 owner");
    if(!u32(v+8) || u32(v+8)>0x7ffffu || u32(v+12)!=1)return held("enemy bootstrap key0 identity");
    /* Step 3: a natural placement enemy carries (0, placement bank). */
    if(map>UINT16_MAX || (xcx_native_enemy_slot_natural()?((u16(v+16)!=map && u16(v+16)) || u16(v+18)>15):
       (u16(v+16)!=map || u16(v+18))))return held("enemy bootstrap key1 map");
    if(u32(v+40)!=xcx_native_enemy_spec_scale())return held("enemy bootstrap key4 scale");
    /* Original43b624/43b654 consume five motion floats and bits0..2.
       Gravity alone changes these values while an undamaged enemy settles.
       The last two bytes are native constructor padding. */
    for(unsigned i=44;i<64;i+=4) {
        float f;memcpy(&f,v+i,4);
        if(!isfinite(f) || fabsf(f)>200000)return held("enemy bootstrap key5 motion");
    }
    if(u16(v+64)>7)return held("enemy bootstrap key5 flags");
    /* key6 (ordinal, data, -, level): a natural placement enemy carries its ordinal. */
    if((u16(v+68) && !xcx_native_enemy_slot_natural()) || u16(v+70)!=xcx_native_enemy_spec_data() || u16(v+72) || v[74]!=xcx_native_enemy_spec_level())
        return held("enemy bootstrap key6 descriptor");
    if(pending) {
        if(v[76] || u64(v+148))return held("enemy constructor HP/parts");
        if(v[156] || v[172] || v[180])return held("enemy constructor optional state");
    } else {
        uint32_t hp=u32(v+80);
        /* Milestone 1: an unknown enemy's first active bootstrap is at full
           HP; the guest binds that maximum and part count from it (the host
           already bound them from its own snapshot). */
        if(v[76]==1 && !reductions && !xcx_native_enemy_spec_max_hp() && hp && hp<=INT32_MAX &&
           (!xcx_native_enemy_spec_bind_max((int32_t)hp) || !xcx_native_enemy_spec_bind_parts(u64(v+148))))
            return held("enemy bootstrap key7 maximum/parts");
        int32_t max_hp=xcx_native_enemy_spec_max_hp();
        if(v[76]!=1 || (reductions?(hp<(uint32_t)xcx_native_enemy_hp_floor() || !max_hp || hp>(uint32_t)max_hp):!xcx_native_enemy_spec_full(hp)))
            return held("enemy bootstrap key7 active HP");
        if(!xcx_native_enemy_spec_parts_ok(u64(v+148)))return held("enemy bootstrap key7 part count");
        /* Relaxed: a broken part (HP 0) is ordinary native state. */
        for(unsigned i=0;i<(unsigned)u64(v+148);i++)if((!u32(v+84+4*i) && !(reductions && relaxed_wire())) || u32(v+84+4*i)>INT32_MAX)
            return held("enemy bootstrap key7 part HP");
        /* Original43b56c leaves presence unset when the new counter equals its
           constructor value. An undamaged active enemy legitimately has0/0. */
        if(v[156]>1)return held("enemy bootstrap key8 counter presence");
        if(v[172]!=1 || !xcx_native_enemy_spec_bind_full_state(u32(v+176)))return held("enemy bootstrap key9 state");
        if(v[180]>1)return held("enemy bootstrap key10 marker");
    }
    for(unsigned i=20;i<40;i+=4) {
        float f;memcpy(&f,v+i,4);if(!isfinite(f) || fabsf(f)>200000)
            return held(i<32?"enemy bootstrap key2 position":"enemy bootstrap key3 angle");
    }
    return 1;
}
/* Called only AFTER pure admission refuses. This comparison identifies a
   meaningful differing key; it never replaces the pure module's decision. */
static int equal_key(unsigned key,const unsigned char *a,const unsigned char *b) {
    if(key==5)return !memcmp(a,b,22);
    if(key==6)return !memcmp(a,b,7);
    if(key==7) {
        uint64_t count=u64(a+72);
        return count<=16 && count==u64(b+72) && !memcmp(a+8,b+8,(size_t)count*4) &&
            a[0]==b[0] && (!a[0] || !memcmp(a+4,b+4,4));
    }
    if(key==8)return a[0]==b[0] && (!a[0] || !memcmp(a+8,b+8,8));
    return !memcmp(a,b,lengths[key]);
}
static int record_refused(const XcxNativeEnemyPropertyRecord *r,
    const XcxNativeEnemyPacketTicket *t,const unsigned char *merged) {
    if(r->native_id!=t->native_id)return held("enemy record ID");
    if((r->kind!=2 && r->kind!=3) || !r->key_mask || (r->key_mask&~0xfffu) ||
       (r->kind==3 && r->key_mask!=0x7ff) || (!t->baseline && r->kind!=3))
        return held("enemy record header");
    if(!xcx_native_player_publication_cutoff(r->sequence,r->purge_sequence))
        return held("enemy record cutoff");
    for(unsigned k=0;k<11;k++)if(r->key_mask&(1u<<k)) {
        const unsigned char *value=r->values[k],*initial=t->initial_values+offsets[k];
        if(!value)return held(record_keys[k]);
        if(!t->baseline || (k!=2 && k!=3 && k!=5 && k!=7 && k!=8)) {
            if(!equal_key(k,value,initial))return held(record_keys[k]);
        } else if(k==7) {
            uint64_t count=u64(value+72);
            if(count>16 || count!=u64(initial+72))return held(record_keys[k]);
            if(!t->allow_part_reduction && memcmp(value+8,initial+8,(size_t)count*4))
                return held(record_keys[k]);
            if(t->allow_part_reduction)for(uint64_t i=0;i<count;i++) {
                uint32_t hp=u32(value+8+4*i);
                if(!hp || hp>u32(initial+8+4*i) ||
                   hp>u32(t->baseline->current+84+4*i))return held(record_keys[k]);
            }
        }
        if(t->baseline && (k==7 || k==8) && value[0]<t->baseline->current[offsets[k]])
            return held(record_keys[k]);
    }
    if(merged[76] && u32(merged+80)!=(uint32_t)t->expected_hp)return held(record_keys[7]);
    if(merged[156] && u64(merged+164)!=t->expected_counter)return held(record_keys[8]);
    if(t->baseline) {
        uint16_t distance=(uint16_t)(r->sequence-t->baseline->last_sequence);
        if(distance==0x8000)return held("enemy record sequence");
        if(!distance || distance>0x8000) {
            for(unsigned k=0;k<11;k++)if((r->key_mask&(1u<<k)) &&
                !equal_key(k,r->values[k],t->baseline->current+offsets[k]))return held(record_keys[k]);
            if(!xcx_native_player_publication_cutoff(t->baseline->last_sequence,r->purge_sequence))
                return held("enemy record cutoff");
        }
    }
    if((r->key_mask&0x800u) || (t->baseline && t->baseline->effect_seen))
        return held("enemy status22 record/history admission");
    return held("enemy record admission");
}
/* Admit the items of one shared enemy id (the current slot's) in a carrier. */
static int admit(int outbound,uint64_t peer,const XcxNativeJointPacket *joint,uint64_t id,
    XcxNativeEnemyBaseline *next) {
    int local=role(),combat=living();
    if(!local)return held("enemy wire disabled");
    if(!joint || !next)return held("enemy wire arguments");
    if(peer!=(local==1?2u:1u))return held("enemy peer");
    *next=BASELINE;
    unsigned records=0,acks=0,controls=0;
    for(unsigned i=0;i<joint->enemy_record_count;i++)records+=joint->enemy_records[i].native_id==id;
    for(unsigned i=0;i<joint->enemy.ack_count;i++)acks+=joint->enemy.acks[i].native_id==id;
    for(unsigned i=0;i<joint->enemy.control_count;i++)controls+=joint->enemy.controls[i].native_id==id;
    if(records>4 || acks>8 || controls>4)return held("enemy section counts");
    if(!records && !acks && !controls)return 1;
    int publication_direction=(local==1)==!!outbound;
    if((records || controls) && !publication_direction)return held("enemy publication direction");
    if(acks && publication_direction)return held("enemy acknowledgement direction");
    if(!id || (id>>48)!=1)return held("enemy host ID");
    if(BASELINE.valid && BASELINE.native_id!=id)return held("enemy baseline ID");
    XcxNativeEnemyWireSnapshot native={0};uint32_t map=0;
    if(local==1) {
        if(!xcx_native_enemies_wire_snapshot(&native))return held("enemy host snapshot unavailable");
        if(native.id!=id)return held("enemy host snapshot ID");
        /* Milestone 1: the host binds the enemy's maximum HP and part count
           from its own first snapshot; later snapshots must match. */
        if(!xcx_native_enemy_spec_bind_max(native.max_hp) ||
           (native.current[76]==1 && !xcx_native_enemy_spec_bind_parts(u64(native.current+148))) ||
           (combat?(native.hp<xcx_native_enemy_hp_floor() || native.hp>native.max_hp):native.hp!=native.max_hp))
            return held("enemy host HP authority");
        map=u16(native.current+16);
    } else if(!xcx_native_enemy_receive_prepare(id,&map))return held(xcx_native_enemy_receive_prepare_refusal());
    for(unsigned i=0;i<joint->enemy.control_count;i++) {
        const XcxNativePlayerPropertyControl *c=&joint->enemy.controls[i];
        if(c->native_id!=id)continue;
        if(!BASELINE.valid || c->sequence!=BASELINE.last_sequence ||
           c->purge_sequence!=c->sequence)return held("enemy completion control");
    }
    for(unsigned i=0;i<joint->enemy_record_count;i++) {
        const XcxNativeEnemyPropertyRecord *r=&joint->enemy_records[i];
        if(r->native_id!=id)continue;
        if((r->kind!=2 && r->kind!=3) || !r->key_mask || (r->key_mask&~0xfffu) ||
           (r->kind==3 && r->key_mask!=0x7ff))return held("enemy record header");
        unsigned char initial[XCX_NATIVE_ENEMY_VALUES],merged[XCX_NATIVE_ENEMY_VALUES];
        if(next->valid)memcpy(initial,next->initial,sizeof initial);
        else if(!flatten(r,initial))return 0;
        if(!bootstrap(initial,map,0))return 0;
        int reductions=combat && next->valid && !constructing(next->current);
        memcpy(merged,next->valid?next->current:initial,sizeof merged);
        for(unsigned k=0;k<11;k++)if(r->key_mask&(1u<<k)) {
            if(!r->values[k])return held(record_keys[k]);
            memcpy(merged+offsets[k],r->values[k],lengths[k]);
        }
        if(!bootstrap(merged,map,reductions))return 0;
        int pending=constructing(merged);
        int activation=next->valid && constructing(next->current) && !pending;
        uint64_t effect_host=0,effect_guest=0;
        if(next->effect_seen || (r->key_mask&0x800u)){
            /* The same path executes on SEND, RECEIVE and immediate PRE.
               Exact native TX provenance is still enforced by player flow.
               Never carry status through a constructor/full rebase. */
            if(!combat || !next->valid || activation || pending || r->kind!=2)
                return held("enemy status22 established living delta required");
            const char *why=NULL;
            if(!xcx_native_enemy_status22_authority(id,&effect_host,&effect_guest,&why))
                return held(why?why:"enemy status22 current authority");
        }
        if(next->valid && !constructing(next->current) && pending)
            return held("enemy active state cannot return to construction");
        if(reductions && u32(merged+80)>u32(next->current+80))
            return held("enemy living HP increase");
        if(activation) {
            uint16_t distance=(uint16_t)(r->sequence-next->last_sequence);
            if(!distance || distance>=0x8000)return held("enemy activation sequence");
            /* Owner, HP presence/parts and scalar readiness advance once.
               Generation, appearance and spawn identity never change. */
            if(memcmp(merged+8,next->current+8,8))return held("enemy activation identity");
            static const unsigned pinned[]={1,4,6};
            for(unsigned k=0;k<sizeof pinned/sizeof *pinned;k++) {
                unsigned key=pinned[k];
                if(!equal_key(key,merged+offsets[key],next->current+offsets[key]))
                    return held("enemy activation identity");
            }
        }
        /* Outbound flow independently matches the complete record to the
           retained native TX snapshot. Live identity and HP remain authority;
           a queued reduction may precede newer live damage, but cannot fall
           below it or exceed the previously sent baseline. */
        if(local==1) {
            const unsigned char *authority=pending?native.initial:native.current;
            static const unsigned identity_keys[]={0,1,4,6};
            for(unsigned k=0;k<sizeof identity_keys/sizeof *identity_keys;k++) {
                unsigned key=identity_keys[k];
                if(!equal_key(key,merged+offsets[key],authority+offsets[key]))
                    return held(record_keys[key]);
            }
            if(!pending) {
                if(reductions) {
                    if((uint32_t)native.hp>u32(merged+80) || native.current[76]!=1 ||
                       !xcx_native_enemy_spec_parts_ok(u64(native.current+148)))return held("enemy host part/HP authority");
                    for(unsigned part=0;part<(unsigned)u64(native.current+148);part++) {
                        uint32_t hp=u32(native.current+84+4*part);
                        if((!hp && !relaxed_wire()) || hp>u32(merged+84+4*part))return held("enemy host part/HP authority");
                    }
                } else if(!equal_key(7,merged+76,native.current+76) || native.hp!=xcx_native_enemy_spec_max_hp())
                    return held("enemy host part/HP authority");
            }
        }
        /* The pure record contract pins one initialization state. Rebase only
           the validated one-way constructor transition through a temporary
           full view; the original record and delivered bytes stay unchanged. */
        XcxNativeEnemyPropertyRecord full;
        if(activation) {
            memcpy(initial,merged,sizeof initial);full=*r;full.kind=3;full.key_mask=0x7ff;
            for(unsigned k=0;k<11;k++)full.values[k]=merged+offsets[k];
        }
        uint64_t counter=u64(merged+164);
        XcxNativeEnemyPacketTicket ticket={.native_id=id,.max_hp=xcx_native_enemy_spec_max_hp(),.expected_hp=(int32_t)u32(merged+80),
            .expected_counter=counter,.initial_values=initial,.initial_size=sizeof initial,
            .baseline=next->valid&&!activation?next:NULL,.allow_part_reduction=(uint8_t)reductions,
            /* Milestone 2: a shared natural enemy's HP may reach 0. */
            .allow_terminal_zero=(uint8_t)(reductions && xcx_native_enemy_death_allowed()),
            .effect_host_id=effect_host,.effect_guest_id=effect_guest};
        XcxNativeEnemyBaseline accepted;
        const XcxNativeEnemyPropertyRecord *checked=activation?&full:r;
        if(!xcx_native_enemy_record_admit(checked,&ticket,&accepted))return record_refused(checked,&ticket,merged);
        *next=accepted;
    }
    return 1;
}
/* Passthrough (experimental). Refusals that are identity, framing or memory
   requirements stay refusals; every other (gameplay value) refusal of a slot's
   records is logged, and the records are applied to the tracked baseline
   exactly as the original receiver applies them (key overlay in order). */
static int identity_refusal(const char *why){
    static const char *const kept[]={"enemy wire disabled","enemy wire arguments","enemy peer","enemy section counts",
        "enemy publication direction","enemy acknowledgement direction","enemy host ID","enemy baseline ID",
        "enemy host snapshot ID","enemy host snapshot unavailable","enemy record header","enemy record ID",
        "enemy initial full required"};
    if(!why)return 1;
    for(unsigned i=0;i<sizeof kept/sizeof *kept;i++)if(!strcmp(why,kept[i]))return 1;
    return 0;
}
static int passthrough_apply(uint64_t id,const XcxNativeJointPacket *joint,XcxNativeEnemyBaseline *next){
    for(unsigned i=0;i<joint->enemy_record_count;i++){
        const XcxNativeEnemyPropertyRecord *r=&joint->enemy_records[i];
        if(r->native_id!=id)continue;
        if((r->kind!=2 && r->kind!=3) || !r->key_mask || (r->key_mask&~0xfffu) || (r->kind==3 && r->key_mask!=0x7ff) ||
           (!next->valid && r->kind!=3))return 0;
        unsigned char merged[XCX_NATIVE_ENEMY_VALUES];
        if(next->valid)memcpy(merged,next->current,sizeof merged);else memset(merged,0,sizeof merged);
        for(unsigned k=0;k<11;k++)if(r->key_mask&(1u<<k)){
            if(!r->values[k])return 0;
            memcpy(merged+offsets[k],r->values[k],lengths[k]);
        }
        if(!next->valid){
            memset(next,0,sizeof *next);next->native_id=id;memcpy(next->initial,merged,sizeof merged);
        }
        next->max_hp=xcx_native_enemy_spec_max_hp();
        memcpy(next->current,merged,sizeof merged);next->last_sequence=r->sequence;next->valid=1;
    }
    return 1;
}
/* V201 (V200 manual: the quest's area refresh retired ten shared enemies on
   the guest; the boss's first full record arrived while the guest's slots were
   not yet initialized, passthrough let the original receiver take it without
   our slot pinning the object, and every later boss update failed framing as
   an unknown id - no boss copy, the guest's quest waited with controls
   locked). On the guest, a full record of an id no slot holds introduces a new
   object: its refusal holds the carrier (the host retransmits) for up to 3 s
   per id, so a slot pins it once ready; after that passthrough as before. */
enum { NEW_OBJECT_HOLD_MS=3000 };
static int holding_new;
int xcx_native_enemy_wire_holding_new(void){return holding_new;}
static struct { uint64_t id,since; } new_holds[8];static unsigned new_hold_next;
static int hold_new_guest_object(uint64_t id,const XcxNativeJointPacket *joint,const char *why){
    if(role()!=2 || !id)return 0;
    int full=0;for(unsigned i=0;i<joint->enemy_record_count;i++)
        if(joint->enemy_records[i].native_id==id && joint->enemy_records[i].kind==3)full=1;
    if(!full)return 0;
    uint64_t bound[XCX_NATIVE_ENEMY_SLOTS];unsigned n=xcx_native_enemy_wire_ids(bound);
    for(unsigned i=0;i<n;i++)if(bound[i]==id)return 0;
    uint64_t now=plat_now_ms();unsigned k=0;
    while(k<8 && new_holds[k].id!=id)k++;
    if(k==8){k=new_hold_next++&7;new_holds[k].id=id;new_holds[k].since=now;
        static unsigned reports;
        if(reports<32){reports++;rt_log("native enemy wire: new host enemy %llx held until a guest slot takes it (%s); at most %u ms",
            (unsigned long long)id,why?why:"refused",(unsigned)NEW_OBJECT_HOLD_MS);}}
    if(now-new_holds[k].since<NEW_OBJECT_HOLD_MS){holding_new=1;return 1;}
    static unsigned expired;
    if(expired<16){expired++;rt_log("native enemy wire: new host enemy %llx still refused after %u ms (%s); passthrough continues",
        (unsigned long long)id,(unsigned)NEW_OBJECT_HOLD_MS,why?why:"refused");}
    return 0;
}
static void note_id(uint64_t *ids,unsigned *n,uint64_t id) {
    for(unsigned i=0;i<*n;i++)if(ids[i]==id)return;
    if(*n<2*XCX_NATIVE_ENEMY_SLOTS)ids[(*n)++]=id;
}
int xcx_native_enemy_wire_admit(int outbound,uint64_t peer,const XcxNativeJointPacket *joint,
    XcxNativeEnemyWireNext *next) {
    refusal="enemy wire admission";holding_new=0;
    if(!next)return held("enemy wire arguments");
    memset(next,0,sizeof *next);
    if(!joint)return held("enemy wire arguments");
    uint64_t ids[2*XCX_NATIVE_ENEMY_SLOTS];unsigned n=0;
    for(unsigned i=0;i<joint->enemy_record_count;i++)note_id(ids,&n,joint->enemy_records[i].native_id);
    for(unsigned i=0;i<joint->enemy.ack_count;i++)note_id(ids,&n,joint->enemy.acks[i].native_id);
    for(unsigned i=0;i<joint->enemy.control_count;i++)note_id(ids,&n,joint->enemy.controls[i].native_id);
    if(!n) {
        /* The original empty-section checks (role and peer) still apply. */
        XcxNativeEnemyBaseline unused;
        if(!admit(outbound,peer,joint,0,&unused))return 0;
        refusal="enemy wire accepted";return 1;
    }
    if(xcx_native_passthrough()) {
        /* V256 (docs/native-adapter-audit-20261123.md, stage 3). Passthrough
           refuses no carrier here and stages nothing for the guest: the
           guest takes host enemies from the original objects in their
           post-reads (coop_native_enemy_receive.c). On the host the only
           thing other modules need from this file is a slot's maximum HP,
           part count and full state, bound by the first admissions of that
           slot's enemy; ids whose slot is bound, ids of no slot and ids of
           enemies that died are the original's alone. (Until V255 a carrier
           naming more ids than we keep slots, or an id without a slot, was
           refused.) */
        if(role()==2){refusal="enemy wire accepted";return 1;}
        for(unsigned i=0;i<n;i++) {
            if(role()!=1 || xcx_native_enemies_natural_dead_id(ids[i]))continue;
            int bound=xcx_native_enemy_slot_of_id(ids[i]);
            if(bound<0 || (xcx_native_enemy_spec_table.slot[bound].bound_max>0 &&
               xcx_native_enemy_spec_table.slot[bound].bound_parts>=0 && xcx_native_enemy_spec_table.slot[bound].bound_state))continue;
            XcxNativeEnemyBaseline accepted;
            unsigned previous=xcx_native_enemy_slot_select((unsigned)bound);
            int ok=admit(outbound,peer,joint,ids[i],&accepted);
            if(!ok){accepted=BASELINE;ok=passthrough_apply(ids[i],joint,&accepted);}
            xcx_native_enemy_slot_select(previous);
            if(!ok || (next->touched&(UINT64_C(1)<<bound)))continue;
            next->touched|=UINT64_C(1)<<bound;next->id[bound]=ids[i];next->slot[bound]=accepted;
            for(unsigned r=0;r<joint->enemy_record_count;r++)
                if(joint->enemy_records[r].native_id==ids[i])next->records|=UINT64_C(1)<<bound;
        }
        refusal="enemy wire accepted";return 1;
    }
    if(n>XCX_NATIVE_ENEMY_SLOTS)return held("enemy wire too many shared enemies");
    /* The carrier's enemy id is its single id (one slot), or a host id. */
    if(!joint->enemy_id || (joint->enemy_id>>48)!=1)return held("enemy host ID");
    if(xcx_native_enemy_slots()<=1 && (n!=1 || joint->enemy_id!=ids[0]))return held("enemy host snapshot ID");
    for(unsigned i=0;i<n;i++) {
        /* Milestone 2: the host's own dead natural enemy (outbound) or one
           whose death the guest followed (inbound): the original publisher's
           last publications for it pass without the living-enemy admission
           (its actor and slot are gone); identity is the recorded dead id. */
        if((role()==1 && xcx_native_enemies_natural_dead_id(ids[i])) ||
           (role()==2 && xcx_native_enemy_receive_natural_dead_id(ids[i])))continue;   /* both directions: ACKs return */
        int s=xcx_native_enemy_wire_slot(ids[i],joint);
        if(s<0)return held("enemy wire ID has no shared slot");
        if(next->touched&(UINT64_C(1)<<s))return held("enemy wire two IDs in one slot");
        XcxNativeEnemyBaseline accepted;
        unsigned previous=xcx_native_enemy_slot_select((unsigned)s);
        int ok=admit(outbound,peer,joint,ids[i],&accepted);
        if(!ok && xcx_native_passthrough() && !identity_refusal(refusal) && !hold_new_guest_object(ids[i],joint,refusal)){
            static unsigned notes;const char *why=refusal;
            accepted=BASELINE;
            ok=passthrough_apply(ids[i],joint,&accepted) && xcx_native_passthrough_note(&notes,"enemy wire",why);
            if(!ok)refusal=why;
        }
        xcx_native_enemy_slot_select(previous);
        if(!ok)return 0;
        next->touched|=UINT64_C(1)<<s;next->id[s]=ids[i];next->slot[s]=accepted;
        for(unsigned r=0;r<joint->enemy_record_count;r++)
            if(joint->enemy_records[r].native_id==ids[i])next->records|=UINT64_C(1)<<s;
    }
    refusal="enemy wire accepted";return 1;
}
static int commit_one(int outbound,const XcxNativeEnemyBaseline *next) {
    if(!role() || !next)return 0;
    if(!next->valid)return 1;
    if((role()==1)!=!!outbound)return 1;
    if((BASELINE.valid && BASELINE.native_id!=next->native_id) || next->valid!=1 ||
       (next->native_id>>48)!=1 || next->max_hp!=xcx_native_enemy_spec_max_hp())return 0;
    if(next->effect_seen && status_reports<8 &&
       (!BASELINE.effect_seen || BASELINE.effect_present!=next->effect_present ||
        u64(BASELINE.effect_row+8)!=u64(next->effect_row+8) || BASELINE.effect_row[72]!=next->effect_row[72])){
        status_reports++;
        rt_log("native enemy status22: %s committed ID %llx sequence %u present %u source %llx revision %u; admitted bytes, no visual claim",
            outbound?"host SEND":"guest POST",(unsigned long long)next->native_id,next->last_sequence,
            next->effect_present,(unsigned long long)u64(next->effect_row+8),next->effect_row[72]);
    }
    BASELINE=*next;return 1;
}
int xcx_native_enemy_wire_commit(int outbound,const XcxNativeEnemyWireNext *next) {
    if(!role() || !next)return 0;
    for(unsigned s=0;s<XCX_NATIVE_ENEMY_SLOTS;s++)if(next->records&(UINT64_C(1)<<s)) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        int ok=commit_one(outbound,&next->slot[s]);
        xcx_native_enemy_slot_select(previous);
        if(!ok)return 0;
    }
    return 1;
}
int xcx_native_enemy_wire_dispatch(Cpu *c,unsigned phase,int success,const XcxNativeEnemyWireNext *next) {
    if(role()!=2 || !next || !next->records)return 0;
    int ok=1;uint64_t staged=0;
    for(unsigned s=0;s<XCX_NATIVE_ENEMY_SLOTS;s++)if(next->records&(UINT64_C(1)<<s)) {
        unsigned previous=xcx_native_enemy_slot_select(s);
        int r=xcx_native_enemy_receive_dispatch(c,next->id[s],phase,success,&next->slot[s]);
        xcx_native_enemy_slot_select(previous);
        if(!r) {ok=0;if(!phase)break;}
        else staged|=UINT64_C(1)<<s;
    }
    if(!phase && !ok) {
        /* Stage all slots or none: withdraw the ones already staged. */
        for(unsigned s=0;s<XCX_NATIVE_ENEMY_SLOTS;s++)if(staged&(UINT64_C(1)<<s)) {
            unsigned previous=xcx_native_enemy_slot_select(s);
            (void)xcx_native_enemy_receive_dispatch(c,next->id[s],2,0,&next->slot[s]);
            xcx_native_enemy_slot_select(previous);
        }
    }
    return ok;
}
