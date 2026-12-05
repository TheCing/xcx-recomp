#include "coop_encounter_runtime.h"
#include "coop_encounter_session.h"
#include "coop_area_gate.h"
#include "coop_enemy_identity.h"
#include "coop_enemy_hp_native.h"
#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define ENCOUNTER_PARTY (MOD_MAIN_BASE + 0x1df58d0ull)
#define ENCOUNTER_HANDLES (MOD_MAIN_BASE + 0x1dc1868ull)
#define ENCOUNTER_READY (MOD_MAIN_BASE + 0x1df58c0ull)
enum { ENCOUNTER_SAMPLE_MS=100, ENCOUNTER_SCAN_LIMIT=1200 };

typedef struct EncounterParty {
    unsigned char bytes[0x54];
    uint64_t actors[4], master, model;
    uint32_t handle, target;
} EncounterParty;
typedef struct EncounterBinding {
    EncounterParty party;
    XcxCoopAreaSnapshot area;
    XcxCoopEnemyIdentity identity;
} EncounterBinding;

static atomic_flag encounter_busy=ATOMIC_FLAG_INIT;
static atomic_bool encounter_dropped=ATOMIC_VAR_INIT(0);
static struct {
    XcxCoopAreaGate gate;
    EncounterParty last_party;
    EncounterBinding binding;
    XcxCoopEnemyAuthorityLocal local;
    uint64_t context, configured_host, token, last_ms, sample_ms, binding_token, offer_after_ms;
    unsigned scans;
    int initialized, role, failed, clock_seen, binding_set;
    /* Session and wire objects are initialized only after the explicit opt-in. */
    XcxCoopEncounterWire *wire;
    XcxCoopEncounterSession session;
    XcxCoopEnemyHpProposal pending_hp;
    uint32_t pending_thread;
    int hp_pending, hp_attempted;
    XcxCoopEnemyHpNativeState native_state;
} encounter;

static int encounter_apply_enabled(void) {
    const char *value=cfg_get("XCX_COOP_ENCOUNTER_APPLY");
    const char *mode=cfg_get("XCX_COOP_MODE");
    return value && !strcmp(value,"mesgen-v1") && mode && !strcmp(mode,"client");
}

static int encounter_enabled(void) {
    const char *enabled=cfg_get("XCX_COOP_ENCOUNTER");
    const char *mode=cfg_get("XCX_COOP_MODE");
    return enabled && !strcmp(enabled,"1") && mode &&
        (!strcmp(mode,"host") || !strcmp(mode,"client"));
}
static int encounter_read(uint64_t address,void *out,size_t size) {
    return address>=0x10000 && address<RT_ADDRESS_LIMIT && size<=RT_ADDRESS_LIMIT-address &&
        plat_mem_read(address,out,size);
}
static int encounter_field(uint64_t address,uint64_t offset,void *out,size_t size) {
    return address>=0x10000 && !(address&7) && offset<=UINT64_MAX-address &&
        encounter_read(address+offset,out,size);
}
static uint64_t encounter_resolve(uint32_t handle) {
    uint8_t ready;uint32_t generation;uint64_t actor;
    if (!(handle&0x7ffffu) || !encounter_read(ENCOUNTER_READY,&ready,1) || !(ready&1)) return 0;
    uint64_t entry=ENCOUNTER_HANDLES+(uint64_t)((handle>>19)&0xfffu)*0x18;
    if (handle&0x80000000u) entry+=0x1a028;
    if (!encounter_read(entry+0x20,&generation,4) || generation!=(handle&0x7ffffu) ||
        !encounter_read(entry+0x10,&actor,8)) return 0;
    return actor;
}
static int encounter_party(EncounterParty *out) {
    EncounterParty p={0};uint8_t type;uint32_t self,flags;
    if (!encounter_read(ENCOUNTER_PARTY,p.bytes,sizeof p.bytes) || p.bytes[0x15]!=1 || p.bytes[0x16]!=1) return 0;
    for (unsigned i=0;i<4;i++) {
        uint32_t handle;memcpy(&handle,p.bytes+0xc+i*0x14,4);
        p.actors[i]=encounter_resolve(handle);
        if (!i) p.handle=handle;
    }
    p.master=p.actors[0];
    if (!p.master || !encounter_field(p.master,0xb4,&type,1) || type!=2 ||
        !encounter_field(p.master,0x130,&self,4) || self!=p.handle ||
        !encounter_field(p.master,0xd0,&flags,4) || (flags&((1u<<6)|(1u<<16))) ||
        !encounter_field(p.master,0x1f0,&p.model,8) || !p.model ||
        !encounter_field(p.master,0x138,&p.target,4)) return 0;
    unsigned char after[sizeof p.bytes];
    if (!encounter_read(ENCOUNTER_PARTY,after,sizeof after) || memcmp(after,p.bytes,sizeof after) ||
        encounter_resolve(p.handle)!=p.master) return 0;
    *out=p;return 1;
}
static int encounter_site(uint64_t master) {
    float xyz[3];
    if (!encounter_field(master,0x50,xyz,sizeof xyz)) return 0;
    for (unsigned i=0;i<3;i++) if (!isfinite(xyz[i])) return 0;
    /* Explicit disposable FN112 experiment, not a general geography identity.
       The normal area gate independently excludes loading/interior bindings. */
    float dx=xyz[0]+1796.23f,dz=xyz[2]-5976.34f;
    return dx*dx+dz*dz<=350.0f*350.0f && fabsf(xyz[1]+37.4f)<=150.0f;
}
static uint64_t encounter_hex(const char *key) {
    const char *value=cfg_get(key);
    if (!value || !*value || strlen(value)>16) return 0;
    for (const char *p=value;*p;p++) if (!((*p>='0'&&*p<='9') || (*p>='a'&&*p<='f') || (*p>='A'&&*p<='F'))) return 0;
    return strtoull(value,NULL,16);
}
static int encounter_same_binding(const EncounterBinding *a,const EncounterBinding *b) {
    return !memcmp(a,b,sizeof *a);
}
/* A complete identity scan is deliberately paired with each published sample.
   A cached actor pointer alone cannot prove unchanged one-member spawn binding. */
static int encounter_observation(const EncounterParty *party,const XcxCoopAreaSnapshot *area,
    const XcxCoopEnemyAuthoritySpec *wanted,uint64_t now,XcxCoopEnemyAuthorityLocal *out) {
    memset(out,0,sizeof *out);
    if (!wanted && !(party->target&0x7ffffu)) return 0;
    if (encounter.scans>=ENCOUNTER_SCAN_LIMIT) return 0;
    encounter.scans++;
    EncounterBinding sample={0};sample.party=*party;sample.area=*area;
    XcxCoopEnemySnapshot enemy={0},after={0};
    if (wanted) {
        if (!xcx_coop_enemy_identity_for_key(MOD_MAIN_BASE,wanted->source_bank_id,wanted->source_ordinal,
                wanted->group_key,encounter_read,encounter_resolve,&sample.identity) ||
            !xcx_coop_observe_enemy_actor(MOD_MAIN_BASE,sample.identity.local_handle,sample.identity.actor,
                party->actors,encounter_read,encounter_resolve,&enemy)) return 0;
    } else {
        if (!xcx_coop_observe_enemy(MOD_MAIN_BASE,party->master,party->actors,encounter_read,encounter_resolve,&enemy) ||
            !xcx_coop_enemy_identity_for_actor(MOD_MAIN_BASE,enemy.local_handle,enemy.actor,
                encounter_read,encounter_resolve,&sample.identity)) return 0;
    }
    if (enemy.battle_component!=sample.identity.battle_component || enemy.enemy_data_id!=sample.identity.enemy_data_id ||
        enemy.hp_depleted || enemy.hp<=0 || enemy.max_hp<=0 || !enemy.level) return 0;
    EncounterParty party_after;XcxCoopAreaSnapshot area_after;
    if (!xcx_coop_observe_enemy_actor(MOD_MAIN_BASE,enemy.local_handle,enemy.actor,party->actors,
            encounter_read,encounter_resolve,&after) || memcmp(&enemy,&after,sizeof enemy) ||
        !encounter_party(&party_after) || memcmp(party,&party_after,sizeof *party) ||
        !xcx_coop_observe_area(MOD_MAIN_BASE,encounter_read,&area_after) || memcmp(area,&area_after,sizeof *area) ||
        !encounter_site(party->master)) return 0;
    uint64_t finished=kern_now_ns()/1000000;
    if (finished<now || finished-now>XCX_COOP_ENEMY_AUTH_MAX_AGE_MS ||
        atomic_load_explicit(&encounter_dropped,memory_order_relaxed)) return 0;
    if (encounter.binding_set && !encounter_same_binding(&encounter.binding,&sample)) return 0;
    if (!encounter.binding_set) {
        encounter.binding=sample;encounter.binding_token=1;encounter.binding_set=1;
        rt_log("coop encounter binding: context %llx role %d master %llx selected %08x actor %llx handle %08x component %llx key %u:%u group %u data %u level %u hp %d/%d token %llu; read-only",
            (unsigned long long)encounter.context,encounter.role,(unsigned long long)party->master,party->target,
            (unsigned long long)enemy.actor,enemy.local_handle,(unsigned long long)enemy.battle_component,
            sample.identity.source_bank_id,sample.identity.source_ordinal,sample.identity.group_key,
            enemy.enemy_data_id,enemy.level,enemy.hp,enemy.max_hp,(unsigned long long)encounter.binding_token);
    }
    out->spec.test_context=encounter.context;
    out->spec.source_bank_id=sample.identity.source_bank_id;out->spec.source_ordinal=sample.identity.source_ordinal;
    out->spec.group_key=sample.identity.group_key;out->spec.member_count=1;
    out->spec.enemy_data_id=enemy.enemy_data_id;out->spec.level=enemy.level;out->spec.max_hp=enemy.max_hp;
    out->binding=encounter.binding_token;out->observed_ms=now;out->hp=enemy.hp;out->ready=1;
    return 1;
}

static int encounter_send(const XcxCoopEncounterMessage *message,uint64_t now) {
    if (!message->type) return 1;
    if (!encounter.wire) return 0;
    int result=xcx_coop_encounter_wire_send(encounter.wire,message);
    if (result==XCX_COOP_ENCOUNTER_WIRE_PACKET) return 1;
    encounter.hp_pending=0;
    XcxCoopEncounterMessage revoke;
    xcx_coop_encounter_session_abort(&encounter.session,XCX_COOP_ENCOUNTER_REASON_TRANSPORT,now,&revoke);
    rt_log("coop encounter transport: send failed result %d; authority revoked, no retry or mutation",result);
    /* A best-effort revocation is not a retry of the failed HP observation. */
    if (revoke.type) (void)xcx_coop_encounter_wire_send(encounter.wire,&revoke);
    return 0;
}
static void encounter_stopped(uint64_t now) {
    if (encounter.failed || encounter.session.phase!=XCX_COOP_ENCOUNTER_TERMINAL) return;
    encounter.failed=1;
    const XcxCoopEncounterWireStats *stats=xcx_coop_encounter_wire_stats(encounter.wire);
    rt_log("coop encounter stopped: ms %llu role %d reason %u phase %u scans %u sent %llu received %llu rejected %llu; terminal, no automatic rearm; native-ticket %d",
        (unsigned long long)now,encounter.role,encounter.session.reason,encounter.session.phase,encounter.scans,
        (unsigned long long)(stats?stats->sent:0),(unsigned long long)(stats?stats->received:0),
        (unsigned long long)(stats?stats->rejected:0),encounter.hp_pending);
    xcx_coop_encounter_wire_close(encounter.wire);encounter.wire=NULL;
}
static void encounter_abort(uint32_t reason,uint64_t now,const char *detail) {
    encounter.hp_pending=0;
    if (!encounter.initialized || encounter.failed) return;
    XcxCoopEncounterMessage out;
    xcx_coop_encounter_session_abort(&encounter.session,reason,now,&out);
    rt_log("coop encounter invalidated: ms %llu role %d detail %s",(unsigned long long)now,encounter.role,detail);
    encounter_send(&out,now);encounter_stopped(now);
}
static int encounter_initialize(uint64_t now) {
    if (encounter.initialized) return !encounter.failed;
    const char *site=cfg_get("XCX_COOP_ENCOUNTER_SITE");
    encounter.context=encounter_hex("XCX_COOP_ENCOUNTER_CONTEXT");
    encounter.configured_host=encounter_hex("XCX_COOP_ENCOUNTER_HOST");
    encounter.token=encounter_hex("XCX_COOP_SESSION");
    encounter.role=!strcmp(cfg_get("XCX_COOP_MODE"),"host")?XCX_COOP_ENCOUNTER_HOST:XCX_COOP_ENCOUNTER_GUEST;
    encounter.initialized=1;
    const char *delay_text=cfg_get("XCX_COOP_ENCOUNTER_DELAY_MS");
    uint64_t delay=0;
    if (delay_text && *delay_text) {
        for (const char *p=delay_text;*p;p++) {
            if (*p<'0' || *p>'9' || delay>120000) { delay=120001;break; }
            delay=delay*10+(unsigned)(*p-'0');
        }
    }
    if (!site || strcmp(site,"fn112-v1") || !encounter.context || !encounter.configured_host || !encounter.token) {
        encounter.failed=1;
        rt_log("coop encounter: invalid explicit FN112 configuration; disabled, no game mutation");return 0;
    }
    if (delay>120000 || now>UINT64_MAX-delay) {
        encounter.failed=1;rt_log("coop encounter: invalid bounded offer delay; disabled");return 0;
    }
    encounter.offer_after_ms=now+delay;
    encounter.wire=xcx_coop_encounter_wire_open(encounter.role,encounter.token,encounter.context,encounter.configured_host);
    XcxCoopEncounterSessionConfig config={0};
    config.role=encounter.role;config.session_token=encounter.token;config.test_context=encounter.context;
    config.host_incarnation=encounter.configured_host;
    config.guest_incarnation=xcx_coop_encounter_wire_guest_incarnation(encounter.wire);
    if (!encounter.wire || xcx_coop_encounter_session_init(&encounter.session,&config,now)<0) {
        encounter.failed=1;xcx_coop_encounter_wire_close(encounter.wire);encounter.wire=NULL;
        rt_log("coop encounter: session open failed; no game mutation");return 0;
    }
    rt_log("coop encounter ready: ms %llu role %d context %llx host %llx guest %llx site fn112-v1; separate read-only protocol, no HP writes",
        (unsigned long long)now,encounter.role,(unsigned long long)encounter.context,
        (unsigned long long)encounter.configured_host,(unsigned long long)config.guest_incarnation);
    if (delay) rt_log("coop encounter preflight: role %d first host offer no earlier than ms %llu; native selection only, no admission yet",
        encounter.role,(unsigned long long)encounter.offer_after_ms);
    return 1;
}
static void encounter_result(int result,const XcxCoopEncounterMessage *out,
    const XcxCoopEnemyHpProposal *proposal,uint64_t now) {
    if (out->type==XCX_COOP_ENCOUNTER_OFFER || out->type==XCX_COOP_ENCOUNTER_OBSERVATION) {
        rt_log("coop encounter host observation: ms %llu type %u context %llx host %llx epoch %llu seq %llu source %llu binding %llu key %u:%u group %u data %u level %u hp %d/%d; read-only",
            (unsigned long long)now,out->type,(unsigned long long)out->snapshot.spec.test_context,
            (unsigned long long)out->snapshot.incarnation,(unsigned long long)out->snapshot.epoch,
            (unsigned long long)out->snapshot.sequence,(unsigned long long)out->snapshot.source_ms,
            (unsigned long long)out->host_binding,out->snapshot.spec.source_bank_id,out->snapshot.spec.source_ordinal,
            out->snapshot.spec.group_key,out->snapshot.spec.enemy_data_id,out->snapshot.spec.level,
            out->snapshot.hp,out->snapshot.spec.max_hp);
    }
    if (result==XCX_COOP_ENCOUNTER_ADMITTED) {
        rt_log("coop encounter admitted: ms %llu role %d context %llx host %llx guest %llx epoch %llu host-binding %llu guest-binding %llu local-hp %d; read-only",
            (unsigned long long)now,encounter.role,(unsigned long long)encounter.context,
            (unsigned long long)encounter.configured_host,(unsigned long long)encounter.session.peer_guest_incarnation,
            (unsigned long long)encounter.session.offer.snapshot.epoch,(unsigned long long)encounter.session.host_binding,
            (unsigned long long)encounter.session.guest_binding,encounter.local.hp);
    }
    if (result==XCX_COOP_ENCOUNTER_PROPOSED && proposal) {
        rt_log("coop encounter HP proposal: ms %llu context %llx host %llx epoch %llu seq %llu source %llu guest-observed %llu local-binding %llu key %u:%u group %u data %u level %u max-hp %d expected-guest-hp %d proposed-absolute-hp %d delta %d; NOT APPLIED, epoch consumed",
            (unsigned long long)now,(unsigned long long)proposal->spec.test_context,
            (unsigned long long)proposal->incarnation,(unsigned long long)proposal->epoch,
            (unsigned long long)proposal->sequence,(unsigned long long)proposal->source_ms,
            (unsigned long long)proposal->local_observed_ms,(unsigned long long)proposal->local_binding,
            proposal->spec.source_bank_id,proposal->spec.source_ordinal,proposal->spec.group_key,
            proposal->spec.enemy_data_id,proposal->spec.level,proposal->spec.max_hp,
            proposal->expected_guest_hp,proposal->target_hp,proposal->target_hp-proposal->expected_guest_hp);
    }
    int sent=encounter_send(out,now);
    if (sent && result==XCX_COOP_ENCOUNTER_PROPOSED && proposal && encounter_apply_enabled() &&
        encounter.role==XCX_COOP_ENCOUNTER_GUEST && !encounter.hp_attempted &&
        !encounter.hp_pending && encounter.binding_set &&
        encounter.session.phase==XCX_COOP_ENCOUNTER_TERMINAL &&
        encounter.session.reason==XCX_COOP_ENCOUNTER_REASON_PROPOSAL &&
        proposal->spec.test_context==encounter.context && proposal->incarnation==encounter.configured_host &&
        proposal->local_binding==encounter.binding_token &&
        proposal->spec.source_bank_id==2 && proposal->spec.source_ordinal==147 &&
        proposal->spec.group_key==0 && proposal->spec.member_count==1 &&
        proposal->spec.enemy_data_id==2139 && proposal->spec.level==28 && proposal->spec.max_hp==106381 &&
        encounter.binding.party.target==encounter.binding.identity.local_handle) {
        encounter.pending_hp=*proposal;
        encounter.pending_thread=plat_thread_id();
        encounter.hp_pending=1;
        rt_log("coop encounter native queued: ms %llu context %llx epoch %llu seq %llu thread %u expected %d target %d; epoch consumed, own-enemy callback required",
            (unsigned long long)now,(unsigned long long)encounter.context,(unsigned long long)proposal->epoch,
            (unsigned long long)proposal->sequence,encounter.pending_thread,proposal->expected_guest_hp,proposal->target_hp);
    }
    encounter_stopped(now);
}

static int encounter_hp_fresh(const XcxCoopEnemyHpProposal *p,uint64_t now) {
    return now>=p->source_ms && now-p->source_ms<=XCX_COOP_ENEMY_AUTH_MAX_AGE_MS &&
        now>=p->local_observed_ms && now-p->local_observed_ms<=XCX_COOP_ENEMY_AUTH_MAX_AGE_MS &&
        now>=p->proposed_ms && now-p->proposed_ms<=XCX_COOP_ENEMY_AUTH_MAX_AGE_MS;
}

void rt_coop_encounter_native_tick(Cpu *cpu,uint64_t actor,float dt) {
    /* Configuration is immutable during a game run. Still cancel a queued
       ticket if disabled, so a later enable cannot revive consumed authority. */
    int enabled=encounter_enabled() && encounter_apply_enabled();
    if (atomic_flag_test_and_set_explicit(&encounter_busy,memory_order_acquire)) {
        if (enabled) atomic_store_explicit(&encounter_dropped,1,memory_order_relaxed);
        return;
    }
    if (!encounter.hp_pending) goto done;
    if (!enabled) { encounter.hp_pending=0;encounter.hp_attempted=1;goto done; }
    uint64_t now=kern_now_ns()/1000000;
    XcxCoopEnemyHpProposal proposal=encounter.pending_hp;
    const char *rejection=NULL;
    if (atomic_exchange_explicit(&encounter_dropped,0,memory_order_relaxed)) rejection="callback contention";
    else if (!encounter_hp_fresh(&proposal,now)) rejection="stale or future proposal";
    if (!rejection && actor==encounter.binding.party.master) {
        EncounterParty master_party;XcxCoopAreaSnapshot master_area;
        if (!isfinite(dt) || dt<=0 || plat_thread_id()!=encounter.pending_thread ||
            !encounter_party(&master_party) || memcmp(&master_party,&encounter.binding.party,sizeof master_party) ||
            !xcx_coop_observe_area(MOD_MAIN_BASE,encounter_read,&master_area) ||
            memcmp(&master_area,&encounter.binding.area,sizeof master_area) || !encounter_site(master_party.master))
            rejection="pending master pause or lifecycle change";
    }
    if (!rejection && actor!=encounter.binding.identity.actor) goto done;
    /* Consume before validation/native dispatch. Neither failed validation nor
       an uncertain native return can be retried by a later actor callback. */
    encounter.hp_pending=0;encounter.hp_attempted=1;
    if (rejection) goto rejected;
    if (!cpu || !cpu->tpidr || !isfinite(dt) || dt<=0 ||
        plat_thread_id()!=encounter.pending_thread ||
        !encounter.binding_set || encounter.role!=XCX_COOP_ENCOUNTER_GUEST ||
        encounter.session.phase!=XCX_COOP_ENCOUNTER_TERMINAL ||
        encounter.session.reason!=XCX_COOP_ENCOUNTER_REASON_PROPOSAL ||
        proposal.spec.test_context!=encounter.context || proposal.incarnation!=encounter.configured_host ||
        proposal.local_binding!=encounter.binding_token ||
        proposal.epoch!=encounter.session.offer.snapshot.epoch ||
        proposal.sequence!=encounter.session.last_sent.snapshot.sequence ||
        proposal.source_ms!=encounter.session.last_sent.snapshot.source_ms ||
        proposal.target_hp!=encounter.session.last_sent.snapshot.hp ||
        memcmp(&proposal.spec,&encounter.local.spec,sizeof proposal.spec) ||
        proposal.expected_guest_hp!=encounter.local.hp || proposal.target_hp<=0 ||
        proposal.target_hp>=proposal.expected_guest_hp) {
        rejection="callback or authority invalid";goto rejected;
    }
    EncounterParty party;XcxCoopAreaSnapshot area;
    if (!encounter_party(&party) || memcmp(&party,&encounter.binding.party,sizeof party) ||
        party.target!=encounter.binding.identity.local_handle ||
        !xcx_coop_observe_area(MOD_MAIN_BASE,encounter_read,&area) ||
        memcmp(&area,&encounter.binding.area,sizeof area) || !encounter_site(party.master)) {
        rejection="target, party or area changed";goto rejected;
    }
    /* An enemy callback can check the settled master gate but cannot advance it. */
    XcxCoopAreaGate gate=encounter.gate;
    if (xcx_coop_area_gate_step(&gate,now,party.master,party.handle,dt,1,&area)!=XCX_COOP_AREA_OBSERVED_OVERWORLD) {
        rejection="unsettled area or pause";goto rejected;
    }
    XcxCoopEnemyAuthorityLocal fresh;
    if (!encounter_observation(&party,&area,&proposal.spec,now,&fresh) ||
        fresh.binding!=proposal.local_binding || fresh.hp!=proposal.expected_guest_hp ||
        memcmp(&fresh.spec,&proposal.spec,sizeof fresh.spec)) {
        rejection="enemy lifecycle or guest HP changed";goto rejected;
    }
    now=kern_now_ns()/1000000;
    if (!encounter_hp_fresh(&proposal,now) || atomic_load_explicit(&encounter_dropped,memory_order_relaxed)) {
        rejection="validation expired or contended";goto rejected;
    }
    uint64_t oldest=proposal.source_ms;
    if (proposal.local_observed_ms<oldest) oldest=proposal.local_observed_ms;
    if (proposal.proposed_ms<oldest) oldest=proposal.proposed_ms;
    if (oldest>UINT64_MAX-XCX_COOP_ENEMY_AUTH_MAX_AGE_MS) {
        rejection="deadline overflow";goto rejected;
    }
    XcxCoopEnemyHpNativeBinding native={0};
    native.actor=actor;native.component=encounter.binding.identity.battle_component;
    native.handle=encounter.binding.identity.local_handle;native.guest_tls=cpu->tpidr;
    native.expected_hp=proposal.expected_guest_hp;native.target_hp=proposal.target_hp;native.max_hp=proposal.spec.max_hp;
    native.earliest_ms=now;native.deadline_ms=oldest+XCX_COOP_ENEMY_AUTH_MAX_AGE_MS;
    XcxCoopEnemyHpNativeOutcome outcome={0};
    int result=xcx_coop_enemy_hp_native_apply(1,&encounter.native_state,cpu,actor,&native,
        encounter_read,encounter_resolve,&outcome);
    /* Native helper already checks its postconditions. Independently reread
       the complete one-member binding for the recorded encounter result. */
    int observed=-1;
    if (result==XCX_COOP_HP_NATIVE_CONFIRMED) {
        XcxCoopEnemyAuthorityLocal after;
        if (encounter_observation(&party,&area,&proposal.spec,kern_now_ns()/1000000,&after)) observed=after.hp;
        if (observed!=proposal.target_hp) result=XCX_COOP_HP_NATIVE_POSTCONDITION;
    }
    rt_log("coop encounter native result: ms %llu context %llx epoch %llu seq %llu actor %llx handle %08x component %llx expected %d target %d damage %d result %d called %d gate %d returned %d native-observed %d identity-observed %d; consumed, no retry",
        (unsigned long long)(kern_now_ns()/1000000),(unsigned long long)encounter.context,
        (unsigned long long)proposal.epoch,(unsigned long long)proposal.sequence,(unsigned long long)actor,
        native.handle,(unsigned long long)native.component,native.expected_hp,native.target_hp,
        native.expected_hp-native.target_hp,result,outcome.called,outcome.gate_result,outcome.returned_hp,outcome.observed_hp,observed);
    goto done;
rejected:
    rt_log("coop encounter native rejected: ms %llu context %llx epoch %llu seq %llu detail %s; no native call, consumed",
        (unsigned long long)now,(unsigned long long)encounter.context,(unsigned long long)proposal.epoch,
        (unsigned long long)proposal.sequence,rejection);
done:
    atomic_flag_clear_explicit(&encounter_busy,memory_order_release);
}

void rt_coop_encounter_tick(uint64_t actor,float dt) {
    if (!encounter_enabled()) return;
    if (atomic_flag_test_and_set_explicit(&encounter_busy,memory_order_acquire)) {
        atomic_store_explicit(&encounter_dropped,1,memory_order_relaxed);return;
    }
    if (encounter.failed) goto done;
    uint8_t type;
    if (!encounter_field(actor,0xb4,&type,1) || type!=2) {
        if (encounter.binding_set && actor==encounter.binding.party.master)
            encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,kern_now_ns()/1000000,"bound master type invalid");
        goto done;
    }
    EncounterParty party;
    if (!encounter_party(&party)) {
        if (encounter.binding_set) encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,kern_now_ns()/1000000,"master invalid");
        goto done;
    }
    if (actor!=party.master) goto done;
    uint64_t now=kern_now_ns()/1000000;
    if (!encounter_initialize(now)) goto done;
    if (atomic_exchange_explicit(&encounter_dropped,0,memory_order_relaxed)) {
        if (encounter.binding_set) { encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"callback contention");goto done; }
        xcx_coop_area_gate_reset(&encounter.gate);
    }
    if (encounter.clock_seen && (now<encounter.last_ms || now-encounter.last_ms>500)) {
        if (now>=encounter.last_ms && !encounter.binding_set && encounter.session.phase==XCX_COOP_ENCOUNTER_WAITING)
            xcx_coop_area_gate_reset(&encounter.gate); // Loading before an offer establishes no encounter authority.
        else {
            encounter_abort(now<encounter.last_ms?XCX_COOP_ENCOUNTER_REASON_CLOCK:XCX_COOP_ENCOUNTER_REASON_GAP,now,"master callback discontinuity");goto done;
        }
    }
    encounter.last_ms=now;encounter.clock_seen=1;
    XcxCoopEncounterMessage out;
    int result=xcx_coop_encounter_session_tick(&encounter.session,now,&out);
    encounter_result(result,&out,NULL,now);if (encounter.failed) goto done;
    XcxCoopAreaSnapshot area;
    int valid=xcx_coop_observe_area(MOD_MAIN_BASE,encounter_read,&area);
    if (encounter.last_party.master && (encounter.last_party.master!=party.master ||
        encounter.last_party.model!=party.model || encounter.last_party.handle!=party.handle))
        xcx_coop_area_gate_reset(&encounter.gate);
    encounter.last_party=party;
    uint32_t area_class=xcx_coop_area_gate_step(&encounter.gate,now,party.master,party.handle,dt,valid,&area);
    if (area_class!=XCX_COOP_AREA_OBSERVED_OVERWORLD || !encounter_site(party.master)) {
        if (encounter.binding_set || encounter.session.phase!=XCX_COOP_ENCOUNTER_WAITING)
            encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"area, pause or FN112 scope invalid");
        goto done;
    }
    if (encounter.binding_set && (memcmp(&party,&encounter.binding.party,sizeof party) ||
        memcmp(&area,&encounter.binding.area,sizeof area))) {
        encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"target, party or area changed");goto done;
    }
    /* Refresh local state before receiving damage; a packet cannot hide a local
       divergent HP sample by being processed ahead of the due observation. */
    const XcxCoopEncounterMessage *offer=xcx_coop_encounter_session_pending_offer(&encounter.session);
    int due=!encounter.sample_ms || now-encounter.sample_ms>=ENCOUNTER_SAMPLE_MS;
    if (due && ((encounter.role==XCX_COOP_ENCOUNTER_HOST && now>=encounter.offer_after_ms) || encounter.binding_set || offer)) {
        encounter.sample_ms=now;
        XcxCoopEnemyAuthorityLocal local;
        const XcxCoopEnemyAuthoritySpec *wanted=encounter.binding_set?&encounter.local.spec:(offer?&offer->snapshot.spec:NULL);
        if (encounter_observation(&party,&area,wanted,now,&local)) {
            encounter.local=local;
            now=kern_now_ns()/1000000;
            result=xcx_coop_encounter_session_observe(&encounter.session,&local,now,&out);
            encounter_result(result,&out,NULL,now);
        } else if (encounter.binding_set || offer)
            encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"enemy observation or lifecycle invalid");
        if (encounter.failed) goto done;
    }
    for (unsigned i=0;i<XCX_COOP_ENCOUNTER_DRAIN_LIMIT;i++) {
        XcxCoopEncounterMessage packet;XcxCoopEnemyHpProposal proposal;
        int received=xcx_coop_encounter_wire_recv(encounter.wire,&packet);
        if (received==XCX_COOP_ENCOUNTER_WIRE_EMPTY) goto done;
        /* Packet arrival and identity scans can take time. Validation uses the
           current processing clock; native samples keep their original time. */
        now=kern_now_ns()/1000000;
        if (received!=XCX_COOP_ENCOUNTER_WIRE_PACKET) {
            encounter_abort(XCX_COOP_ENCOUNTER_REASON_TRANSPORT,now,"rejected or failed datagram");goto done;
        }
        if (encounter.binding_set && (encounter.role==XCX_COOP_ENCOUNTER_GUEST ||
            encounter.session.phase==XCX_COOP_ENCOUNTER_WAIT_ACK)) {
            XcxCoopEnemyAuthorityLocal fresh;
            if (!encounter_observation(&party,&area,&encounter.local.spec,now,&fresh)) {
                encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"packet-time local validation failed");goto done;
            }
            encounter.local=fresh;encounter.sample_ms=now;
            now=kern_now_ns()/1000000;
            result=xcx_coop_encounter_session_observe(&encounter.session,&fresh,now,&out);
            encounter_result(result,&out,NULL,now);if (encounter.failed) goto done;
        }
        result=xcx_coop_encounter_session_receive(&encounter.session,&packet,
            encounter.binding_set?&encounter.local:NULL,now,&out,&proposal);
        encounter_result(result,&out,&proposal,now);if (encounter.failed) goto done;
        offer=xcx_coop_encounter_session_pending_offer(&encounter.session);
        if (offer) {
            XcxCoopEnemyAuthorityLocal local;
            if (!encounter_observation(&party,&area,&offer->snapshot.spec,now,&local)) {
                encounter_abort(XCX_COOP_ENCOUNTER_REASON_LOCAL,now,"offered enemy not independently valid");goto done;
            }
            encounter.local=local;encounter.sample_ms=now;
            now=kern_now_ns()/1000000;
            result=xcx_coop_encounter_session_observe(&encounter.session,&local,now,&out);
            encounter_result(result,&out,NULL,now);if (encounter.failed) goto done;
        }
    }
    encounter_abort(XCX_COOP_ENCOUNTER_REASON_BUFFER,now,"receive budget exhausted");
done:
    atomic_flag_clear_explicit(&encounter_busy,memory_order_release);
}
