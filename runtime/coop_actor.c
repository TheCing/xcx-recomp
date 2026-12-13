// Experimental party actor adapter. The generator validates the complete main NSO
// before inserting its hooks. All guest access stays on that actor's update thread.
// Off is the default; probe only reads; script drives the second existing inner actor.
#include "coop_native_cost.h"
#include "coop_actor.h"
#include "coop_native_player_probe.h"
#include "coop_native_players.h"
#include "coop_native_skell.h"
#include "coop_native_companions.h"
#include "coop_native_enemies.h"
#include "coop_native_enemy_receive.h"
#include "coop_actor_link.h"
#include "coop_observe.h"
#include "coop_locomotion_observe.h"
#include "coop_enemy_identity.h"
#include "coop_enemy_channel.h"
#include "coop_enemy_boundary.h"
#include "coop_enemy_death_observe.h"
#include "coop_combat_observe.h"
#include "coop_encounter_runtime.h"
#include "coop_native_actions.h"
#include "coop_area_gate.h"
#include "coop_action_journal.h"
#include "coop_action_playback.h"
#include "cfg.h"
#include "dispatch.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define PARTY (MOD_MAIN_BASE + 0x1df58d0ull)
#define HANDLES (MOD_MAIN_BASE + 0x1dc1868ull)
#define HANDLES_READY (MOD_MAIN_BASE + 0x1df58c0ull)
#define SET_POSITION (MOD_MAIN_BASE + 0x1ed3f8ull)
#define SET_INTENT (MOD_MAIN_BASE + 0x1ee8ecull)
#define SLOT_COUNT 4

enum { MODE_OFF, MODE_PROBE, MODE_SCRIPT, MODE_HOST, MODE_CLIENT };
enum { MOVEMENT_POSE, MOVEMENT_PROBE, MOVEMENT_INTENT };
typedef struct ActorBinding {
    uint32_t master_handle, follower_handle;
    uint64_t master, actor, component, child;
} ActorBinding;
static atomic_int mode = ATOMIC_VAR_INIT(-1);
static atomic_flag busy = ATOMIC_FLAG_INIT;
// Contended observations are coalesced and never replayed as action edges.
static atomic_bool local_jump_dropped = ATOMIC_VAR_INIT(0);
static atomic_bool local_action_fault = ATOMIC_VAR_INIT(0);
static struct {
    uint32_t handles[SLOT_COUNT];
    uint64_t actors[SLOT_COUNT], ticks[SLOT_COUNT];
    uint64_t script_actor, last_ns, calls;
    float anchor[3], leader_previous[3], expected[3];
    double phase;
    void *position;
    XcxCoopTransport *transport;
    uint64_t sent_ns, sampled_ns;
    uint32_t area;
    int area_auto;
    uint32_t area_class;
    XcxCoopAreaGate area_gate;
    int transport_attempted, peer_visible;
    uint64_t peer_restarts, peer_timeouts;
    int movement_checked, movement;
    uint64_t pre_ticks, intent_actor;
    float goal_anchor[3];
    uint64_t goal_moved_ns, goal_tick_ns;
    int goal_valid, arrival_latched;
    ActorBinding binding;
    uint64_t local_actor, local_last_ns;
    uint32_t local_handle;
    int local_paused, binding_invalid;
    int observe_checked, observe_enabled, observed, observed_area, observed_enemy;
    uint64_t observe_ns, observe_actor;
    XcxCoopAreaSnapshot area_observation;
    XcxCoopEnemySnapshot enemy_observation;
    XcxCoopPartyIdentity identities[SLOT_COUNT];
    XcxCoopLocomotionObservation locomotion[2];
    int locomotion_valid[2];
    uint64_t identity_ns;
    int enemy_identity_valid;
    XcxCoopEnemyIdentity enemy_identity;
    uint64_t diagnostic_ns;
    XcxCoopEnemyChannel *enemy_channel;
    int enemy_channel_checked, enemy_remote_live, enemy_remote_matched;
    uint32_t enemy_channel_target;
    XcxCoopEnemyState enemy_remote;
    XcxCoopEnemyIdentity remote_identity;
    int remote_identity_valid;
    uint64_t remote_lookup_ns;
    int32_t remote_guest_hp,remote_guest_max_hp;
    XcxCoopNativeActions native_actions;
    uint64_t action_edge_id;
    uint64_t action_end_last_ns;
    uint32_t action_flags;
    unsigned action_end_attempts;
    int action_suspended;
    int actions_checked,actions_enabled,action_flags_seen,action_jump_active,action_cleanup;
    uint64_t tracking_log_ns;
    int tracking_log_reason;
    uint64_t local_jump_ns;
    unsigned local_jump_count, local_jump_drop_reports;
    int local_jump_capped;
    XcxCoopActionJournal action_journal;
    XcxCoopActionPlayback action_playback;
    uint64_t action_tx_actor, action_tx_component, action_tx_child;
    uint32_t action_tx_handle;
    int action_tx_live, action_tx_fault_pending, action_tx_rearm;
    int action_rx_blocked;
    uint64_t action_binding_id, action_frame_id;
} state;

static int semantic_actions_enabled(void) {
    const char *actions=cfg_get("XCX_COOP_ACTIONS"), *timing=cfg_get("XCX_COOP_JUMP_TIMING");
    const char *movement=cfg_get("XCX_COOP_MOVEMENT");
    return actions && !strcmp(actions,"1") && timing && !strcmp(timing,"1") &&
        movement && !strcmp(movement,"intent");
}

static void local_action_discontinuity(void) {
    if (state.action_journal.snapshot.ready)
        rt_log("coop semantic jump: capture continuity lost; epoch %llu disarmed until a fresh baseline",
            (unsigned long long)state.action_journal.snapshot.epoch);
    xcx_coop_action_journal_fault(&state.action_journal);
    state.action_tx_fault_pending=1;
    state.action_tx_rearm=0;
}

static void playback_reset(uint64_t now, int forget) {
    if (!semantic_actions_enabled() || !state.action_binding_id) return;
    xcx_coop_action_playback_reset(&state.action_playback,state.action_binding_id,now/1000000,forget);
    if (!forget) state.action_cleanup=state.action_jump_active;
}

// Called with busy held. A coalesced notice makes no exact loss-count claim.
static void local_jump_report_drops(void) {
    if (state.local_jump_drop_reports >= 16 ||
        !atomic_exchange_explicit(&local_jump_dropped, 0, memory_order_relaxed)) return;
    state.local_jump_drop_reports++;
    rt_log("coop native jump: one or more observations dropped during adapter contention; diagnostic stream incomplete%s",
        state.local_jump_drop_reports == 16 ? "; further drop notices suppressed" : "");
}

static int read_at(uint64_t a, void *out, size_t size) {
    return a >= 0x10000 && a < RT_ADDRESS_LIMIT && size <= RT_ADDRESS_LIMIT - a &&
           plat_mem_read(a, out, size);
}

// A handle encodes a 12-bit pool index, a 19-bit generation, and a second-pool bit.
// Mirrors the checks performed by main+0x1a2dc without calling or initializing game code.
static uint64_t resolve(uint32_t handle) {
    uint8_t initialized;
    uint32_t generation;
    uint64_t actor;
    if (!(handle & 0x7ffffu) || !read_at(HANDLES_READY, &initialized, 1) || !(initialized & 1)) return 0;
    uint64_t entry = HANDLES + (uint64_t)((handle >> 19) & 0xfffu) * 0x18;
    if (handle & 0x80000000u) entry += 0x1a028;
    if (!read_at(entry + 0x20, &generation, 4) || generation != (handle & 0x7ffffu) ||
        !read_at(entry + 0x10, &actor, 8)) return 0;
    return actor;
}

static int position(uint64_t actor, float xyz[3]) {
    if (!read_at(actor + 0x50, xyz, 12)) return 0;
    for (int i = 0; i < 3; i++) if (!isfinite(xyz[i]) || fabsf(xyz[i]) > 200000.0f) return 0;
    return 1;
}

static float distance2(const float a[3], const float b[3]) {
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x*x + y*y + z*z;
}

// Optional read-only diagnostics. A scene candidate is deliberately not used as
// a loaded-area assertion, and process-local enemy handles are not network IDs.
static void enemy_channel_observe(int selected, float dt, uint64_t now, int area_valid,
    const XcxCoopAreaSnapshot *area, int enemy_valid, const XcxCoopEnemySnapshot *enemy, const uint64_t actors[4]) {
    if (!state.enemy_channel_checked) {
        state.enemy_channel_checked=1;
        const char *enabled=cfg_get("XCX_COOP_ENEMY_PROBE"), *token=cfg_get("XCX_COOP_SESSION");
        if (enabled && !strcmp(enabled,"1") && state.transport && token &&
            (selected==MODE_HOST || selected==MODE_CLIENT)) {
            state.enemy_channel=xcx_coop_enemy_channel_open(selected==MODE_HOST?XCX_COOP_ENEMY_HOST:XCX_COOP_ENEMY_GUEST,
                strtoull(token,NULL,16));
            rt_log("coop enemy probe: %s; diagnostic snapshots only, no game mutation",state.enemy_channel?"ready":"open failed");
        }
    }
    if (!state.enemy_channel) return;
    uint64_t ms=now/1000000;
    int ready=isfinite(dt) && dt>0 && (!state.area_auto || state.area) && area_valid && area->controller_available && !area->transition_active;
    if (!ready || (selected==MODE_HOST && state.enemy_channel_target!=enemy->local_handle)) {
        xcx_coop_enemy_channel_reset(state.enemy_channel,ms);
        state.enemy_channel_target=enemy->local_handle;
        state.enemy_remote_live=0;
    }
    if (selected==MODE_HOST) {
        if (ready && enemy_valid && state.enemy_identity_valid && state.enemy_identity.local_handle==enemy->local_handle &&
            state.enemy_identity.actor==enemy->actor) {
            XcxCoopEnemyState sample={0};
            memcpy(sample.map,area->map_name,sizeof sample.map);
            sample.scene_type=area->scene_type;sample.source_bank_id=state.enemy_identity.source_bank_id;
            sample.source_ordinal=state.enemy_identity.source_ordinal;
            sample.group_key=state.enemy_identity.group_key;sample.enemy_data_id=enemy->enemy_data_id;sample.level=enemy->level;
            sample.hp=enemy->hp;sample.max_hp=enemy->max_hp;sample.x=enemy->xyz[0];sample.y=enemy->xyz[1];sample.z=enemy->xyz[2];
            xcx_coop_enemy_channel_send(state.enemy_channel,&sample,ms);
        }
        return;
    }
    xcx_coop_enemy_channel_poll(state.enemy_channel,ms);
    XcxCoopEnemyState remote;
    int live=ready && xcx_coop_enemy_channel_sample(state.enemy_channel,ms,&remote);
    if (!ready) xcx_coop_enemy_channel_reset(state.enemy_channel,ms);
    int same_map=live && remote.scene_type==area->scene_type && !strcmp(remote.map,area->map_name);
    if (!same_map || (state.remote_identity_valid &&
        (remote.source_bank_id!=state.remote_identity.source_bank_id || remote.source_ordinal!=state.remote_identity.source_ordinal ||
         remote.group_key!=state.remote_identity.group_key))) {
        state.remote_identity_valid=0;state.remote_lookup_ns=0;
    }
    if (same_map && !state.remote_identity_valid && (!state.remote_lookup_ns || now<state.remote_lookup_ns || now-state.remote_lookup_ns>=1000000000ull)) {
        state.remote_identity_valid=xcx_coop_enemy_identity_for_key(MOD_MAIN_BASE,remote.source_bank_id,remote.source_ordinal,
            remote.group_key,read_at,resolve,&state.remote_identity);
        state.remote_lookup_ns=now;
    }
    XcxCoopEnemySnapshot paired={0};
    int matched=same_map && state.remote_identity_valid &&
        xcx_coop_observe_enemy_actor(MOD_MAIN_BASE,state.remote_identity.local_handle,state.remote_identity.actor,actors,read_at,resolve,&paired) &&
        paired.enemy_data_id==remote.enemy_data_id;
    if (state.remote_identity_valid && !matched) state.remote_identity_valid=0;
    if (live!=state.enemy_remote_live || matched!=state.enemy_remote_matched ||
        (live && memcmp(&remote,&state.enemy_remote,sizeof remote)) ||
        (matched && (paired.hp!=state.remote_guest_hp || paired.max_hp!=state.remote_guest_max_hp))) {
        if (live) rt_log("coop enemy probe: received key %u:%u group %u map %s data %u host-level %u host-hp %d/%d spawn-match %d guest-level %u guest-hp %d/%d; no game mutation",
            remote.source_bank_id,remote.source_ordinal,remote.group_key,remote.map,remote.enemy_data_id,remote.level,remote.hp,remote.max_hp,
            matched,paired.level,paired.hp,paired.max_hp);
        else rt_log("coop enemy probe: no fresh host observation");
    }
    if (live) state.enemy_remote=remote;
    state.remote_guest_hp=paired.hp;state.remote_guest_max_hp=paired.max_hp;
    state.enemy_remote_live=live;state.enemy_remote_matched=matched;
}

static void observe_world(int selected, float dt, uint64_t actor, const uint64_t actors[SLOT_COUNT], const unsigned char *party) {
    if (!state.observe_checked) {
        state.observe_checked = 1;
        const char *setting = cfg_get("XCX_COOP_OBSERVE");
        state.observe_enabled = setting && !strcmp(setting, "1");
    }
    if (!state.observe_enabled) return;
    local_jump_report_drops();
    uint64_t now = kern_now_ns();
    if (state.observed && state.observe_actor == actor && now >= state.observe_ns && now-state.observe_ns < 200000000ull) return;
    if (!state.diagnostic_ns || now < state.diagnostic_ns || now-state.diagnostic_ns >= 2000000000ull) {
        XcxCoopTargetDiagnostic d;
        xcx_coop_observe_target_diagnostic(MOD_MAIN_BASE,actor,read_at,resolve,&d);
        for (int i=0;i<2;i++) {
            uint64_t context=0,vtable=0;
            if (actors[i] && read_at(actors[i]+0x1e0,&context,8) && context && read_at(context,&vtable,8))
                rt_log("coop diagnostic: control slot %d context %llx vtable %llx",i,(unsigned long long)context,(unsigned long long)vtable);
        }
        rt_log("coop diagnostic: mask %04x local type %u self %08x id %u slot %u label-length %u prefix %02x%02x%02x%02x target %08x actor %llx type %u self %08x id %u component %llx vtable %llx owner %08x resolved %llx cache %llx hp %d/%d; unvalidated scalars",
            d.fields_read,d.local_type,d.local_self_handle,d.local_data_id,d.local_party_slot,d.local_label_length,
            d.local_label_prefix[0],d.local_label_prefix[1],d.local_label_prefix[2],d.local_label_prefix[3],
            d.target_handle,(unsigned long long)d.target_actor,d.target_type,d.target_self_handle,d.target_data_id,
            (unsigned long long)d.battle_component,(unsigned long long)d.battle_vtable,d.owner_handle,
            (unsigned long long)d.owner_actor,(unsigned long long)d.owner_cache,d.hp,d.max_hp);
        uint64_t component=0,child=0,records=0;
        uint32_t count=0,raw[32]={0};
        uint8_t ready=0;
        if (read_at(actor+0x1f8,&component,8) && component && read_at(component+0x20,&child,8) && child &&
            read_at(child+0x1e0,&records,8) && read_at(child+0x1e8,&count,4) && read_at(child+0x20,&ready,1)) {
            size_t n=count<8?count:8;
            int valid=!n || read_at(records,raw,n*16);
            rt_log("coop diagnostic: tag-header child %llx ready %u count %u records %llx read %d first-eight %u:%x %u:%x %u:%x %u:%x %u:%x %u:%x %u:%x %u:%x",
                (unsigned long long)child,ready,count,(unsigned long long)records,valid,
                raw[0],raw[3],raw[4],raw[7],raw[8],raw[11],raw[12],raw[15],
                raw[16],raw[19],raw[20],raw[23],raw[24],raw[27],raw[28],raw[31]);
        }
        state.diagnostic_ns=now;
    }
    for (int i=0;i<SLOT_COUNT;i++) {
        uint32_t handle;
        memcpy(&handle,party+0xc+i*0x14,4);
        XcxCoopPartyIdentity identity;
        if (xcx_coop_observe_party(handle,actors[i],read_at,resolve,&identity) &&
            memcmp(&identity,&state.identities[i],sizeof identity)) {
            state.identities[i]=identity;
            rt_log("coop observe: party slot %d handle %08x actor %llx character %u native-slot %u label %s",
                   i,handle,(unsigned long long)actors[i],identity.character_data_id,identity.party_slot,identity.label);
        }
        if (i < 2) {
            uint64_t component = 0, child = 0;
            XcxCoopLocomotionObservation movement = {0};
            int valid = actors[i] && resolve(handle) == actors[i] &&
                read_at(actors[i]+0x1f8,&component,8) && component &&
                read_at(component+0x20,&child,8) && child &&
                xcx_coop_locomotion_observe(actors[i],component,child,&movement) &&
                resolve(handle) == actors[i];
            if (!state.observed || valid != state.locomotion_valid[i] ||
                (valid && memcmp(&movement,&state.locomotion[i],sizeof movement))) {
                rt_log("coop observe: locomotion slot %d valid %d ready %u records %u tags %016llx %016llx %016llx %016llx %016llx ignored %u max-ignored %u",
                    i,valid,movement.ready,movement.record_count,
                    (unsigned long long)movement.active_tags[0],(unsigned long long)movement.active_tags[1],
                    (unsigned long long)movement.active_tags[2],(unsigned long long)movement.active_tags[3],
                    (unsigned long long)movement.active_tags[4],movement.ignored_tag_count,movement.max_ignored_tag);
                state.locomotion[i]=movement;state.locomotion_valid[i]=valid;
            }
            if (state.actions_enabled && valid) {
                int airborne=xcx_coop_locomotion_tag_active(&movement,117);
                float xyz[3];
                if ((airborne || (i==1 && state.action_jump_active)) && position(actors[i],xyz))
                    rt_log("coop jump sample: ms %llu slot %d actor %llx airborne %d xyz %.3f %.3f %.3f",
                        (unsigned long long)(now/1000000),i,(unsigned long long)actors[i],airborne,xyz[0],xyz[1],xyz[2]);
            }
        }
    }
    XcxCoopAreaSnapshot area;
    int area_valid=xcx_coop_observe_area(MOD_MAIN_BASE,read_at,&area);
    if (!state.observed || area_valid!=state.observed_area ||
        (area_valid && memcmp(&area,&state.area_observation,sizeof area))) {
        if (area_valid) rt_log("coop observe: scene candidate type %u map %s extra %u:%u controller %u active %u flags %x callback %llx adjustor %llx phase %s; not loaded-area proof",
            area.scene_type,area.map_name,area.extra_available,area.extra_id,area.controller_available,area.transition_active,
            area.controller_flags,(unsigned long long)area.callback,(unsigned long long)area.adjustor,area.phase_label);
        else rt_log("coop observe: scene candidate unavailable or changing");
        state.area_observation=area;
    }
    XcxCoopEnemySnapshot enemy;
    int enemy_valid=xcx_coop_observe_enemy(MOD_MAIN_BASE,actor,actors,read_at,resolve,&enemy);
    if (!state.observed || enemy_valid!=state.observed_enemy ||
        (enemy_valid && memcmp(&enemy,&state.enemy_observation,sizeof enemy))) {
        if (enemy_valid) rt_log("coop observe: enemy local-handle %08x data-id %u actor %llx hp %d/%d depleted %u level %u family %u xyz %.3f %.3f %.3f; read-only",
            enemy.local_handle,enemy.enemy_data_id,(unsigned long long)enemy.actor,enemy.hp,enemy.max_hp,enemy.hp_depleted,
            enemy.level,enemy.family,enemy.xyz[0],enemy.xyz[1],enemy.xyz[2]);
        else rt_log("coop observe: no validated enemy target");
        state.enemy_observation=enemy;
    }
    state.observed_area=area_valid;state.observed_enemy=enemy_valid;state.observed=1;
    // Cache only diagnostic output. Never reuse this cached record for writes.
    // Full reverse lookup can scan thousands of records; retry failures slowly.
    if (enemy_valid && (!state.identity_ns || now < state.identity_ns ||
        (state.enemy_identity_valid && (state.enemy_identity.local_handle != enemy.local_handle || state.enemy_identity.actor != enemy.actor)) ||
        (!state.enemy_identity_valid && now-state.identity_ns >= 5000000000ull))) {
        XcxCoopEnemyIdentity identity;
        int valid = xcx_coop_enemy_identity_for_actor(MOD_MAIN_BASE,enemy.local_handle,enemy.actor,read_at,resolve,&identity);
        if (!valid) {
            XcxCoopEnemyIdentityDiagnostic d;
            xcx_coop_enemy_identity_diagnostic(MOD_MAIN_BASE,enemy.local_handle,enemy.actor,read_at,resolve,&d);
            rt_log("coop diagnostic: enemy-key status %u root %llx manager %llx vtable %llx seen %u singles %u multi %u empty %u nodes %u matches %u current %u:%u record %llx vtable %llx key %u bank %u ordinal %u members %u sentinel %llx matched-key %u:%u members %u",
                d.status,(unsigned long long)d.root,(unsigned long long)d.manager,(unsigned long long)d.manager_vtable,
                d.records_seen,d.single_records,d.multi_records,d.empty_records,d.nodes_seen,d.target_matches,
                d.current_list,d.current_index,(unsigned long long)d.current_record,(unsigned long long)d.current_vtable,
                d.current_key,d.current_bank,d.current_ordinal,d.current_members,(unsigned long long)d.current_sentinel,
                d.matched_bank,d.matched_key,d.matched_members);
            for (int i=0;i<2;i++) rt_log("coop diagnostic: enemy-list %d ptr %llx vtable %llx bank %u capacity %u count %u source %llx records %llx",
                i,(unsigned long long)d.lists[i].pointer,(unsigned long long)d.lists[i].vtable,d.lists[i].bank,
                d.lists[i].capacity,d.lists[i].count,(unsigned long long)d.lists[i].source,(unsigned long long)d.lists[i].records);
        }
        if (!state.identity_ns || valid != state.enemy_identity_valid || (valid && memcmp(&identity,&state.enemy_identity,sizeof identity))) {
            rt_log("coop observe: enemy key valid %d bank %u group %u ordinal %u data %u local-handle %08x; candidate only",
                valid,identity.source_bank_id,identity.group_key,identity.source_ordinal,identity.enemy_data_id,identity.local_handle);
            state.enemy_identity=identity;state.enemy_identity_valid=valid;
        }
        state.identity_ns=now;
    }
    if (!enemy_valid) { state.identity_ns=0; state.enemy_identity_valid=0; }
    enemy_channel_observe(selected,dt,now,area_valid,&area,enemy_valid,&enemy,actors);
    state.observe_ns=now;state.observe_actor=actor;
}

static int configured_mode(void) {
    int current = atomic_load_explicit(&mode, memory_order_acquire);
    if (current >= 0) return current;
    const char *value = cfg_get("XCX_COOP_MODE");
    int next = value && !strcmp(value, "probe") ? MODE_PROBE :
               value && !strcmp(value, "script") ? MODE_SCRIPT :
               value && !strcmp(value, "host") ? MODE_HOST :
               value && !strcmp(value, "client") ? MODE_CLIENT : MODE_OFF;
    int expected = -1;
    if (atomic_compare_exchange_strong_explicit(&mode, &expected, next, memory_order_release, memory_order_relaxed)) {
        if (next) rt_log("coop actor: %s mode; checked update hook reached; existing party slot 1 only",
                         value);
        return next;
    }
    return expected;
}

// Revalidate the native local inner actor without calling a guest helper. This
// is separate from the remote follower's action binding: observing it never
// authorizes a native action or changes that binding.
static int local_jump_binding(uint64_t actor, uint32_t handle) {
    unsigned char party[0x18], current[0x18];
    uint32_t self, flags, owner;
    uint64_t model, component, child, vtable, cache, check;
    uint8_t type, ready;
    if (!read_at(PARTY,party,sizeof party) || !party[0x15] || party[0x16] != 1 ||
        memcmp(party+0xc,&handle,4) || resolve(handle) != actor ||
        !read_at(actor+0x130,&self,4) || self != handle ||
        !read_at(actor+0xb4,&type,1) || type != 2 ||
        !read_at(actor+0xd0,&flags,4) || (flags & ((1u<<6)|(1u<<16))) ||
        !read_at(actor+0x1f0,&model,8) || !model ||
        !read_at(actor+0x1f8,&component,8) || !component ||
        !read_at(component,&vtable,8) || vtable != MOD_MAIN_BASE+0x1c2e6b0ull ||
        !read_at(component+8,&owner,4) || owner != handle ||
        !read_at(component+0x10,&cache,8) || cache != actor ||
        !read_at(component+0x20,&child,8) || !child ||
        !read_at(child,&vtable,8) || vtable != MOD_MAIN_BASE+0x1c34c18ull ||
        !read_at(child+0x20,&ready,1) || !ready) return 0;
    return read_at(PARTY,current,sizeof current) && !memcmp(party,current,sizeof party) &&
        resolve(handle) == actor && read_at(actor+0x1f8,&check,8) && check == component &&
        read_at(component+0x20,&check,8) && check == child;
}

void rt_coop_actor_local_jump(uint64_t actor, int edge) {
    int selected = configured_mode();
    if ((selected != MODE_HOST && selected != MODE_CLIENT) || !actor || (edge != 1 && edge != 2)) return;
    const char *actions = cfg_get("XCX_COOP_ACTIONS"), *observe = cfg_get("XCX_COOP_OBSERVE");
    int capture=semantic_actions_enabled();
    int diagnostic=actions && !strcmp(actions,"1") && observe && !strcmp(observe,"1");
    if (!capture && !diagnostic) return;
    if (atomic_flag_test_and_set_explicit(&busy,memory_order_acquire)) {
        if (diagnostic) atomic_store_explicit(&local_jump_dropped,1,memory_order_relaxed);
        if (capture) atomic_store_explicit(&local_action_fault,1,memory_order_relaxed);
        return;
    }
    local_jump_report_drops();
    uint64_t now = kern_now_ns();
    if (state.local_actor != actor) goto done;
    if (!state.local_handle || state.local_paused ||
        !state.local_last_ns || now < state.local_last_ns || now-state.local_last_ns > 250000000ull ||
        now < state.local_jump_ns || !state.area_auto || state.area != 1 ||
        !local_jump_binding(actor,state.local_handle)) goto invalid;
    XcxCoopAreaSnapshot area;
    XcxCoopAreaGate gate = state.area_gate;
    int valid = xcx_coop_observe_area(MOD_MAIN_BASE,read_at,&area);
    // Require the already-settled automatic gate and a fresh coherent snapshot.
    // A copy avoids extending or changing the real movement gate's lifecycle.
    if (xcx_coop_area_gate_step(&gate,now/1000000,actor,state.local_handle,1.0f,valid,&area) != 1 ||
        !local_jump_binding(actor,state.local_handle)) goto invalid;
    if (capture) {
        uint64_t component=0,child=0;
        if (atomic_exchange_explicit(&local_action_fault,0,memory_order_relaxed)) local_action_discontinuity();
        if (!state.action_tx_live || !state.action_journal.snapshot.ready ||
            state.action_tx_actor!=actor || state.action_tx_handle!=state.local_handle ||
            !read_at(actor+0x1f8,&component,8) || !read_at(component+0x20,&child,8) ||
            state.action_tx_component!=component || state.action_tx_child!=child) goto invalid;
        if (xcx_coop_action_journal_append(&state.action_journal,now/1000000,(uint32_t)edge)!=XCX_COOP_JOURNAL_EVENTS)
            local_action_discontinuity();
    }
    if (!diagnostic) goto done;
    if (state.local_jump_count >= 128) {
        if (!state.local_jump_capped) {
            state.local_jump_capped = 1;
            rt_log("coop native jump: 128-publication diagnostic limit reached; further observations suppressed");
        }
        goto done;
    }
    state.local_jump_ns = now;
    state.local_jump_count++;
    rt_log("coop native jump: ms %llu actor %llx handle %08x generation %u edge %s count %u; native publication returned; diagnostic only",
        (unsigned long long)(now/1000000),(unsigned long long)actor,state.local_handle,
        state.local_handle & 0x7ffffu,edge == 1 ? "start" : "release",state.local_jump_count);
    goto done;
invalid:
    if (capture) local_action_discontinuity();
done:
    atomic_flag_clear_explicit(&busy,memory_order_release);
}

// Transmit lifecycles are local-only. A peer restart must not cause two peers to
// repeatedly invalidate each other's epochs. Faults publish one disarmed snapshot
// before rearming; an area/pause transition cannot publish until eligible again.
static void local_action_lifecycle(uint64_t now, uint64_t actor, uint32_t handle, int paused) {
    if (!semantic_actions_enabled()) return;
    uint64_t component=0,child=0;
    int eligible=!paused && state.area_auto && state.area==1 && local_jump_binding(actor,handle) &&
        read_at(actor+0x1f8,&component,8) && read_at(component+0x20,&child,8);
    if (!state.action_journal.snapshot.epoch) {
        xcx_coop_action_journal_begin(&state.action_journal,now/1000000);
        xcx_coop_action_journal_fault(&state.action_journal);
    }
    if (atomic_exchange_explicit(&local_action_fault,0,memory_order_relaxed)) local_action_discontinuity();
    if (!eligible) {
        xcx_coop_action_journal_fault(&state.action_journal);
        state.action_tx_live=0;
        state.action_tx_fault_pending=state.action_tx_rearm=0;
        return;
    }
    if (!state.action_tx_live || state.action_tx_rearm || state.action_tx_actor!=actor ||
        state.action_tx_handle!=handle || state.action_tx_component!=component || state.action_tx_child!=child) {
        xcx_coop_action_journal_begin(&state.action_journal,now/1000000);
        state.action_tx_live=1;
        state.action_tx_fault_pending=state.action_tx_rearm=0;
        state.action_tx_actor=actor;state.action_tx_handle=handle;
        state.action_tx_component=component;state.action_tx_child=child;
    }
    XcxCoopActionSnapshot snapshot;
    if (xcx_coop_action_journal_export(&state.action_journal,now/1000000,&snapshot)==XCX_COOP_JOURNAL_FAULT)
        state.action_tx_fault_pending=1;
}

// Called only while busy is held. Pose remains the saved diagnostic baseline.
static int movement_mode(void) {
    if (!state.movement_checked) {
        state.movement_checked = 1;
        const char *value = cfg_get("XCX_COOP_MOVEMENT");
        state.movement = !value || !strcmp(value, "pose") ? MOVEMENT_POSE :
                         !strcmp(value, "intent") ? MOVEMENT_INTENT : MOVEMENT_PROBE;
        rt_log("coop movement: %s; selected follower only; original actor components remain active",
               state.movement == MOVEMENT_POSE ? "pose" : state.movement == MOVEMENT_INTENT ? "intent" : "read-only probe");
    }
    return state.movement;
}

static void set_position(Cpu *c, uint64_t actor, const float p[3], float yaw) {
    if (!state.position) state.position = mem_kernel_alloc(16, 16);
    if (!state.position) return;
    memcpy(state.position, p, 3 * sizeof(float));
    uint32_t yaw_bits;
    memcpy(&yaw_bits, &yaw, sizeof yaw_bits);
    Cpu saved = *c;
    c->v[0] = yaw_bits;
    rt_call(c, SET_POSITION, 2, actor, (uint64_t)(uintptr_t)state.position);
    *c = saved;
    rt_fpcr_sync(c);
}

static int script_target(uint64_t actor, const float current[3], const float leader[3], float p[3], float *yaw) {
    uint64_t now = kern_now_ns();
    if (state.script_actor != actor || !state.last_ns || now - state.last_ns > 1000000000ull ||
        distance2(leader, state.leader_previous) > 400.0f || distance2(current, state.expected) > 225.0f) {
        state.script_actor = actor;
        memcpy(state.anchor, current, sizeof state.anchor);
        memcpy(state.expected, current, sizeof state.expected);
        state.phase = 0;
        state.last_ns = now;
        rt_log("coop actor: script anchor %.3f %.3f %.3f; reset on actor replacement, long pause or teleport",
               current[0], current[1], current[2]);
    }
    double elapsed = now >= state.last_ns ? (double)(now - state.last_ns) * 1e-9 : 0;
    state.last_ns = now;
    memcpy(state.leader_previous, leader, sizeof state.leader_previous);
    if (elapsed > .05) elapsed = .05;
    if (elapsed <= 0) return 0;
    state.phase += elapsed * .6;
    if (state.phase > 6.283185307179586) state.phase -= 6.283185307179586;
    p[0] = state.anchor[0] + 1.5f * (float)sin(state.phase);
    p[1] = state.anchor[1];
    p[2] = state.anchor[2] + 1.5f * ((float)cos(state.phase) - 1.0f);
    *yaw = (float)(state.phase + 1.5707963267948966);
    memcpy(state.expected, p, sizeof state.expected);
    return 1;
}

static void script(Cpu *c, uint64_t actor, const float current[3], const float leader[3]) {
    float p[3], yaw;
    if (!script_target(actor, current, leader, p, &yaw)) return;
    set_position(c, actor, p, yaw);
    if (!(state.ticks[1] % 120))
        rt_log("coop actor: scripted slot 1 target %.3f %.3f %.3f; game setter returned", p[0], p[1], p[2]);
}

// First network experiment: two local processes in the same manually selected
// test area. No map transition, appearance, animation, combat or save replication.
static void network_reset(uint64_t now, const char *reason) {
    if (state.transport) xcx_coop_transport_reset(state.transport, now / 1000000);
    if (state.enemy_channel) xcx_coop_enemy_channel_reset(state.enemy_channel,now/1000000);
    state.enemy_remote_live=state.enemy_remote_matched=0;
    state.enemy_identity_valid=0;state.identity_ns=0;
    state.remote_identity_valid=0;state.remote_lookup_ns=0;
    state.action_flags_seen=0;state.action_cleanup=state.action_jump_active;
    playback_reset(now,0);
    state.sampled_ns = 0;
    state.goal_valid = 0;
    if (state.peer_visible) {
        state.peer_visible = 0;
        rt_log("coop network: remote driving inactive; %s; waiting for a fresh sample", reason);
    }
}

static void network_local(int selected, uint64_t actor, uint32_t handle, const float xyz[3], float dt) {
    if (!state.transport_attempted) {
        state.transport_attempted = 1;
        const char *token_text = cfg_get("XCX_COOP_SESSION");
        const char *area_text = cfg_get("XCX_COOP_AREA");
        size_t token_size = token_text ? strlen(token_text) : 0;
        int token_valid = token_size && token_size <= 16 &&
                          strspn(token_text, "0123456789abcdefABCDEF") == token_size;
        uint64_t token = token_valid ? strtoull(token_text, NULL, 16) : 0;
        int automatic=area_text && !strcmp(area_text,"auto");
        if (!token || !area_text || (!automatic && strcmp(area_text, "1"))) {
            rt_log("coop network: refused; require nonzero hex coop_session and coop_area=1 or auto");
            return;
        }
        state.area_auto=automatic;
        state.area = automatic?0:1;
        uint16_t local = selected == MODE_HOST ? 27870 : 27871;
        uint16_t remote = selected == MODE_HOST ? 27871 : 27870;
        state.transport = xcx_coop_transport_open(local, remote, token);
        rt_log("coop network: loopback %u -> %u %s; same-area presence only", local, remote,
               state.transport ? "ready" : "failed to bind");
    }
    if (!state.transport) return;
    uint64_t now = kern_now_ns();
    int paused = !isfinite(dt) || dt <= 0;
    if (state.local_actor && (state.local_actor != actor || state.local_handle != handle ||
        state.local_paused != paused || now < state.local_last_ns || now - state.local_last_ns > 500000000ull)) {
        network_reset(now, "local pause, replacement or update gap");
        state.sent_ns = 0;
        state.action_tx_live=0;
    }
    state.local_actor = actor;
    state.local_handle = handle;
    state.local_last_ns = now;
    state.local_paused = paused;
    if (state.area_auto) {
        XcxCoopAreaSnapshot area;
        int valid=xcx_coop_observe_area(MOD_MAIN_BASE,read_at,&area);
        uint32_t candidate=xcx_coop_area_gate_step(&state.area_gate,now/1000000,actor,handle,dt,valid,&area);
        // Only the observed overworld class is enabled. Interior class identity
        // is not yet uniquely geographic, so it remains recognized but blocked.
        uint32_t allowed=candidate==1?1:0;
        if (candidate!=state.area_class) {
            rt_log("coop area: candidate class %u; remote driving %s; 30-unit guard retained",
                candidate,allowed?"eligible after settling":"blocked");
            state.area_class=candidate;
        }
        if (allowed!=state.area) {
            state.area=allowed;
            network_reset(now,"native scene gate changed");state.sent_ns=0;
        }
    }
    local_action_lifecycle(now,actor,handle,paused);
    xcx_coop_transport_poll(state.transport, now / 1000000);
    const XcxCoopTransportStats *stats = xcx_coop_transport_stats(state.transport);
    if (stats->restarts != state.peer_restarts || stats->timeouts != state.peer_timeouts) {
        // Poll can expire or replace the sender and accept its first fresh packet
        // in one call. Availability alone therefore cannot identify a new action
        // session. Keep that valid pose, but never interpret its airborne flag as
        // an edge belonging to the previous sender. Preserve any old release.
        state.peer_restarts = stats->restarts;
        state.peer_timeouts = stats->timeouts;
        state.action_flags_seen = 0;
        state.action_cleanup = state.action_jump_active;
        playback_reset(now,0);
        state.goal_valid = 0;
        rt_log("coop action: peer lifecycle changed; adopting fresh flags after pending release; restarts %llu timeouts %llu",
               (unsigned long long)state.peer_restarts, (unsigned long long)state.peer_timeouts);
    }
    if (paused || (state.area_auto && !state.area)) {
        // Drain while paused but never keep a queued pose or publish a paused
        // actor as an actively simulated player. Resume needs a new packet.
        xcx_coop_transport_reset(state.transport, now / 1000000);
        return;
    }
    if (!state.sent_ns || now - state.sent_ns >= 50000000) {
        // The game's yaw setter writes sin(yaw)/cos(yaw) into these basis elements.
        float sine = 0, cosine = 0;
        if (!read_at(actor + 0x30, &sine, 4) || !read_at(actor + 0x38, &cosine, 4) ||
            !isfinite(sine) || !isfinite(cosine) || sine*sine + cosine*cosine < .01f) return;
        XcxCoopState local = {.area = state.area, .x = xyz[0], .y = xyz[1], .z = xyz[2],
                             .yaw = atan2f(sine, cosine)};
        uint64_t component=0,child=0;
        XcxCoopLocomotionObservation tags;
        if (read_at(actor+0x1f8,&component,8) && component && read_at(component+0x20,&child,8) && child &&
            xcx_coop_locomotion_observe(actor,component,child,&tags) && tags.ready &&
            tags.record_count>tags.ignored_tag_count) {
            local.locomotion_flags=XCX_COOP_LOCOMOTION_KNOWN;
            if (xcx_coop_locomotion_tag_active(&tags,117)) local.locomotion_flags|=XCX_COOP_LOCOMOTION_AIRBORNE;
            if (xcx_coop_locomotion_tag_active(&tags,4)) local.locomotion_flags|=XCX_COOP_LOCOMOTION_DASH;
        }
        if (semantic_actions_enabled()) {
            XcxCoopActionSnapshot snapshot;
            xcx_coop_action_journal_export(&state.action_journal,now/1000000,&snapshot);
            int sent=xcx_coop_transport_send_actions(state.transport,&local,&snapshot,now/1000000);
            if (sent && state.action_tx_fault_pending && !snapshot.ready) state.action_tx_rearm=1;
        } else xcx_coop_transport_send(state.transport, &local, now / 1000000);
        state.sent_ns = now;
    }
}

static int network_target(const float leader[3], XcxCoopState *pose) {
    if (!state.transport) return 0;
    uint64_t now = kern_now_ns();
    float dt = state.sampled_ns && now >= state.sampled_ns ? (float)((now - state.sampled_ns) * 1e-9) : 0;
    state.sampled_ns = now;
    int available = xcx_coop_transport_sample(state.transport, now / 1000000, dt, pose);
    float p[3] = {pose->x, pose->y, pose->z};
    available = available && state.area && pose->area == state.area && distance2(p, leader) < 900.0f;
    if (available != state.peer_visible) {
        state.peer_visible = available;
        rt_log("coop network: remote driving %s", available ? "active" : "inactive; normal party AI resumes");
    }
    return available;
}

static void network_remote(Cpu *c, uint64_t actor, const float leader[3]) {
    XcxCoopState pose = {0};
    if (!network_target(leader, &pose)) return;
    float p[3] = {pose.x, pose.y, pose.z};
    set_position(c, actor, p, pose.yaw);
    if (!(state.ticks[1] % 120)) {
        const XcxCoopTransportStats *stats = xcx_coop_transport_stats(state.transport);
        rt_log("coop network: applied %.3f %.3f %.3f sent %llu received %llu rejected %llu",
               p[0], p[1], p[2], (unsigned long long)stats->sent,
               (unsigned long long)stats->received, (unsigned long long)stats->rejected);
    }
}

static int movement_actor(uint64_t actor, float xyz[3], float leader[3], uint64_t *component, uint64_t *child,
                          ActorBinding *binding) {
    unsigned char party[0x54];
    uint32_t master_handle, follower_handle, flags;
    uint64_t model;
    if (!read_at(PARTY, party, sizeof party)) return 0;
    memcpy(&master_handle, party + 0xc, 4);
    memcpy(&follower_handle, party + 0x20, 4);
    uint64_t master = resolve(master_handle);
    if (!master || resolve(follower_handle) != actor || master == actor ||
        party[0x16] != 1 || party[0x2a] != 1 || !party[0x15] || party[0x29] ||
        !read_at(actor + 0xd0, &flags, 4) || (flags & ((1u << 16) | (1u << 6))) ||
        !plat_mem_readable(actor, 0x248) || !position(actor, xyz) || !position(master, leader) ||
        distance2(xyz, leader) >= 900.0f || !read_at(actor + 0x1f0, &model, 8) || !model ||
        !read_at(actor + 0x1f8, component, 8) || !*component ||
        !read_at(*component + 0x20, child, 8) || !*child || !plat_mem_readable(*child, 0x2bc)) return 0;
    if (binding) *binding = (ActorBinding){master_handle, follower_handle, master, actor, *component, *child};
    return 1;
}

static int same_binding(const ActorBinding *a, const ActorBinding *b) {
    return a->master_handle == b->master_handle && a->follower_handle == b->follower_handle &&
           a->master == b->master && a->actor == b->actor && a->component == b->component && a->child == b->child;
}

static int action_edge(Cpu *cpu, const ActorBinding *binding, enum XcxCoopNativeActionEdge edge) {
    XcxCoopNativeActionBinding b={binding->master_handle,binding->follower_handle,binding->master,
        binding->actor,binding->component,binding->child};
    int result=xcx_coop_native_action_apply(1,&state.native_actions,cpu,binding->actor,&b,resolve,++state.action_edge_id,edge);
    rt_log("coop action: jump-%s edge %llu follower %08x result %d; experimental native event",
        edge==XCX_COOP_JUMP_START?"start":"end",(unsigned long long)state.action_edge_id,binding->follower_handle,result);
    return result;
}

// A rejected release must not erase a submitted start. Retry only on the same
// validated binding, at most three times and no faster than every 100 ms. A failed
// budget suspends jump requests until actual ownership/component replacement.
static int action_release(Cpu *cpu, const ActorBinding *binding) {
    state.action_cleanup=1;
    state.action_flags_seen=0;
    if (state.action_suspended) return 0;
    uint64_t now=kern_now_ns();
    if (state.action_end_attempts) {
        if (now<state.action_end_last_ns) { state.action_end_last_ns=now;return 0; }
        if (now-state.action_end_last_ns<100000000ull) return 0;
    }
    state.action_end_last_ns=now;
    ++state.action_end_attempts;
    if (action_edge(cpu,binding,XCX_COOP_JUMP_END)==XCX_COOP_ACTION_CALLED) {
        state.action_jump_active=0;state.action_cleanup=0;
        state.action_end_attempts=0;state.action_end_last_ns=0;
        return 1;
    }
    if (state.action_end_attempts>=3) {
        state.action_suspended=1;
        rt_log("coop action: jump release rejected three times; jump requests suspended until binding replacement");
    }
    return 0;
}

static void semantic_remote_actions(Cpu *cpu, const ActorBinding *binding, int available) {
    uint64_t now=kern_now_ns(), ms=now/1000000;
    XcxCoopActionBatch batch={0};
    uint32_t boundary=xcx_coop_transport_take_actions(state.transport,ms,&batch);
    if (boundary) playback_reset(now,0);
    int blocked=!state.area_auto || !state.area || !available;
    if (blocked != state.action_rx_blocked) {
        state.action_rx_blocked=blocked;
        xcx_coop_transport_reset_actions(state.transport,ms);
        playback_reset(now,0);
        batch.count=0;
    }
    if (!state.area_auto || !state.area) return;
    if (state.action_suspended) return;
    if (state.action_cleanup || xcx_coop_action_playback_cleanup_binding(&state.action_playback)) {
        if (state.action_jump_active && !action_release(cpu,binding)) return;
        state.action_cleanup=0;
        xcx_coop_action_playback_cleanup_done(&state.action_playback,state.action_binding_id);
        return; // Events consumed during cleanup must never become a catch-up jump.
    }
    if (blocked) return;
    int result=xcx_coop_action_playback_enqueue(&state.action_playback,state.action_binding_id,ms,&batch);
    if (result==XCX_COOP_PLAYBACK_FAULT || result==XCX_COOP_PLAYBACK_INVALID) goto discontinuity;
    XcxCoopActionRequest request;
    result=xcx_coop_action_playback_step(&state.action_playback,state.action_binding_id,ms,++state.action_frame_id,&request);
    if (result==XCX_COOP_PLAYBACK_CLEANUP || result==XCX_COOP_PLAYBACK_FAULT) goto discontinuity;
    if (result!=XCX_COOP_PLAYBACK_EDGE) return;
    int called;
    if (request.edge==XCX_COOP_JOURNAL_START) {
        called=action_edge(cpu,binding,XCX_COOP_JUMP_START)==XCX_COOP_ACTION_CALLED;
        state.action_jump_active=called;
    } else called=action_release(cpu,binding);
    xcx_coop_action_playback_ack(&state.action_playback,request.id,request.binding,called);
    rt_log("coop semantic jump: ms %llu source_ms %llu sequence %llu edge %s called %d; source-timed publication",
        (unsigned long long)ms,(unsigned long long)request.source_ms,(unsigned long long)request.source_sequence,
        request.edge==XCX_COOP_JOURNAL_START?"start":"release",called);
    if (!called && request.edge==XCX_COOP_JOURNAL_RELEASE) goto discontinuity;
    return;
discontinuity:
    rt_log("coop semantic jump: playback reset result %d reason %d; pending starts discarded, active release retained",
        result,state.action_playback.reason);
    playback_reset(now,0);
    xcx_coop_transport_reset_actions(state.transport,ms);
}

static void remote_actions(Cpu *cpu, const ActorBinding *binding, int available, uint32_t flags) {
    if (!state.actions_checked) {
        state.actions_checked=1;
        const char *value=cfg_get("XCX_COOP_ACTIONS");
        state.actions_enabled=value && !strcmp(value,"1");
        if (state.actions_enabled) rt_log("coop action: %s enabled; local camera/input ownership unchanged by adapter",
            semantic_actions_enabled()?"guarded source-timed jump playback":"guarded jump approximation");
    }
    if (!state.actions_enabled) return;
    if (semantic_actions_enabled()) {
        semantic_remote_actions(cpu,binding,available);
        return;
    }
    if (!state.area) {
        if (state.action_jump_active) state.action_cleanup=1;
        state.action_flags_seen=0;
        return; // Keep the release obligation; never dispatch into a blocked area.
    }
    if (state.action_suspended) return;
    if (state.action_cleanup || !available || !(flags&XCX_COOP_LOCOMOTION_KNOWN)) {
        state.action_flags_seen=0;
        if (state.action_jump_active && !action_release(cpu,binding)) return;
        state.action_cleanup=0;
    }
    if (!available || !(flags&XCX_COOP_LOCOMOTION_KNOWN)) return;
    if (!state.action_flags_seen) {
        state.action_flags=flags;state.action_flags_seen=1;
        return; // Fresh bindings/sessions adopt a baseline, never replay an old airborne state.
    }
    int old_jump=(state.action_flags&XCX_COOP_LOCOMOTION_AIRBORNE)!=0;
    int new_jump=(flags&XCX_COOP_LOCOMOTION_AIRBORNE)!=0;
    state.action_flags=flags;
    if (!old_jump && new_jump)
        state.action_jump_active=action_edge(cpu,binding,XCX_COOP_JUMP_START)==XCX_COOP_ACTION_CALLED;
    else if (old_jump && !new_jump && state.action_jump_active) {
        if (action_release(cpu,binding)) {
            state.action_flags=flags;state.action_flags_seen=1;
        }
    }
}

static void movement_trace(uint64_t component, uint64_t child, const char *stage, uint64_t tick) {
    if (tick > 8 && tick % 30) return;
    uint64_t vtable = 0, update = 0, child_vtable = 0;
    float angles[3] = {0}, vector[3] = {0};
    unsigned char ready = 0;
    read_at(component, &vtable, 8);
    read_at(vtable + 0x38, &update, 8);
    read_at(child, &child_vtable, 8);
    read_at(child + 0x20, &ready, 1);
    read_at(child + 0x290, angles, sizeof angles);
    read_at(child + 0x2b0, vector, sizeof vector);
    rt_log("coop movement: %s tick %llu component %llx vtable %llx update %llx child %llx vtable %llx ready %u angles %.3f %.3f strength %.3f vector %.3f %.3f %.3f",
           stage, (unsigned long long)tick, (unsigned long long)component, (unsigned long long)vtable,
           (unsigned long long)update, (unsigned long long)child, (unsigned long long)child_vtable,
           ready, angles[0], angles[1], angles[2], vector[0], vector[1], vector[2]);
}

static void set_intent(Cpu *c, uint64_t actor, const float vector[3], float strength) {
    if (!state.position) state.position = mem_kernel_alloc(16, 16);
    if (!state.position) return;
    memcpy(state.position, vector, 3 * sizeof(float));
    uint32_t bits;
    memcpy(&bits, &strength, sizeof bits);
    Cpu saved = *c;
    c->v[0] = bits;
    rt_call(c, SET_INTENT, 2, actor, (uint64_t)(uintptr_t)state.position);
    *c = saved;
    rt_fpcr_sync(c);
}

// The native locomotion state retains a short input history. Reversing toward a
// stationary goal every time that history overshoots causes small walking loops.
// Latch arrival only for a settled goal; moving targets retain continuous pursuit.
static int goal_settled(uint64_t now) {
    return state.goal_valid && now >= state.goal_moved_ns &&
           now - state.goal_moved_ns >= 250000000ull;
}

static int arrived(const float target[3], float distance, uint64_t now) {
    float dx = target[0] - state.goal_anchor[0], dz = target[2] - state.goal_anchor[2];
    if (!state.goal_valid || now < state.goal_tick_ns || now - state.goal_tick_ns > 1000000000ull ||
        dx*dx + dz*dz > .025f*.025f) {
        memcpy(state.goal_anchor, target, sizeof state.goal_anchor);
        state.goal_moved_ns = now;
        state.arrival_latched = 0;
        state.goal_valid = 1;
    }
    state.goal_tick_ns = now;
    if (distance > .45f) state.arrival_latched = 0;
    if (distance <= .22f && goal_settled(now))
        state.arrival_latched = 1;
    return state.arrival_latched;
}

// Full-strength native turning can orbit a nearby stationary goal without ever
// entering the arrival radius. Slow that final approach after arrived() has
// established a settled target. Keep moving/far goals and arrival hysteresis
// unchanged; the native locomotion system still owns speed, turning and collision.
static float approach_strength(float distance, uint64_t now) {
    float strength = fminf(1.0f, distance * 1.5f);
    if (distance <= 3.0f && goal_settled(now)) strength = fminf(strength, .35f);
    return strength;
}

// Submit a world-space movement direction downstream of camera-relative input.
// The original actor update handles locomotion, collision and animation. No actor
// transform, party master, input mapping or camera ownership is changed here.
void rt_coop_actor_pre_tick(Cpu *c, uint64_t actor, float dt) {
    int selected = configured_mode();
    if (!selected || atomic_flag_test_and_set_explicit(&busy, memory_order_acquire)) return;
    int movement = movement_mode();
    if (movement == MOVEMENT_POSE) goto done;
    float xyz[3], leader[3];
    uint64_t component, child;
    ActorBinding binding = {0};
    if (!isfinite(dt) || dt <= 0 || !movement_actor(actor, xyz, leader, &component, &child, &binding)) {
        if (state.binding.actor == actor) state.binding_invalid = 1;
        if (state.intent_actor == actor) { state.intent_actor = 0; state.goal_valid = 0; }
        goto done;
    }
    int binding_unchanged=same_binding(&state.binding,&binding);
    if (state.binding_invalid || !binding_unchanged) {
        if (state.binding.actor) network_reset(kern_now_ns(), "follower ownership or component replacement");
        state.binding = binding;
        state.binding_invalid = 0;
        state.pre_ticks = 0;
        state.intent_actor = 0;
        state.script_actor = 0;
        state.goal_valid = 0;
        state.action_flags_seen=0;
        if (!binding_unchanged) {
            state.action_jump_active=0;state.action_cleanup=0;state.action_suspended=0;
            state.action_end_attempts=0;state.action_end_last_ns=0;
            ++state.action_binding_id;
            playback_reset(kern_now_ns(),1);
        }
        rt_log("coop movement: acquired follower handle %08x actor %llx; master handle %08x actor %llx; component %llx child %llx",
               binding.follower_handle, (unsigned long long)actor, binding.master_handle,
               (unsigned long long)binding.master, (unsigned long long)component, (unsigned long long)child);
    }
    ++state.pre_ticks;
    movement_trace(component, child, "before-movement", state.pre_ticks);
    if (movement == MOVEMENT_PROBE || selected == MODE_PROBE || !rt_dispatch_lookup(SET_INTENT)) goto done;
    float target[3] = {0}, yaw;
    int available = 0;
    uint32_t action_flags=0;
    if (selected == MODE_SCRIPT) available = script_target(actor, xyz, leader, target, &yaw);
    else if (selected == MODE_HOST || selected == MODE_CLIENT) {
        XcxCoopState pose = {0};
        available = network_target(leader, &pose);
        action_flags=pose.locomotion_flags;
        target[0] = pose.x; target[1] = pose.y; target[2] = pose.z;
    }
    float vector[3] = {0}, strength = 0, distance = 0;
    int tracking_reason = available ? 0 : 1;
    if (available) {
        uint64_t target_now = kern_now_ns();
        float x = target[0] - xyz[0], z = target[2] - xyz[2];
        distance = sqrtf(x*x + z*z);
        if (!isfinite(distance) || !isfinite(target[1]) || fabsf(target[1] - xyz[1]) > 3.0f) {
            available = 0;
            tracking_reason = 2;
        }
        else if (!arrived(target, distance, target_now) && distance > .12f) {
            vector[0] = x / distance; vector[2] = z / distance;
            strength = approach_strength(distance, target_now);
        }
    }
    uint64_t tracking_now = kern_now_ns();
    if (state.observe_enabled && (!state.tracking_log_ns || tracking_reason != state.tracking_log_reason ||
        tracking_now < state.tracking_log_ns || tracking_now - state.tracking_log_ns >= 250000000ull)) {
        rt_log("coop tracking: ms %llu eligible %d reason %s horizontal %.3f vertical %.3f current %.3f %.3f %.3f target %.3f %.3f %.3f flags %x",
               (unsigned long long)(tracking_now / 1000000), available,
               tracking_reason == 2 ? "vertical-or-invalid" : tracking_reason == 1 ? "peer-or-area" : "ready",
               distance, target[1] - xyz[1], xyz[0], xyz[1], xyz[2], target[0], target[1], target[2], action_flags);
        state.tracking_log_ns = tracking_now;
        state.tracking_log_reason = tracking_reason;
    }
    if (selected==MODE_HOST || selected==MODE_CLIENT) {
        uint64_t before=state.action_edge_id;
        remote_actions(c,&binding,available,action_flags);
        if (before!=state.action_edge_id) {
            ActorBinding after;
            if (!movement_actor(actor,xyz,leader,&component,&child,&after) || !same_binding(&binding,&after)) {
                state.binding_invalid=1;state.intent_actor=0;state.goal_valid=0;
                goto done;
            }
        }
    }
    if (!available) {
        // Release the last submitted intent once; normal AI takes over next frame.
        if (state.intent_actor == actor && (selected==MODE_SCRIPT || state.area)) set_intent(c, actor, vector, 0);
        state.intent_actor = 0;
        state.goal_valid = 0;
        goto done;
    }
    set_intent(c, actor, vector, strength);
    state.intent_actor = actor;
    if (state.pre_ticks <= 8 || !(state.pre_ticks % 30)) {
        rt_log("coop movement: intent tick %llu strength %.3f direction %.3f %.3f %.3f distance %.3f current %.3f %.3f %.3f target %.3f %.3f %.3f",
               (unsigned long long)state.pre_ticks, strength, vector[0], vector[1], vector[2], distance,
               xyz[0], xyz[1], xyz[2], target[0], target[1], target[2]);
        movement_trace(component, child, "submitted", state.pre_ticks);
    }
done:
    atomic_flag_clear_explicit(&busy, memory_order_release);
}

void rt_coop_actor_tick(Cpu *c, uint64_t actor, float dt) {
    xcx_native_player_probe_actor(c,actor,dt);
    {XCX_COST_BEGIN;xcx_native_players_actor(c,actor,dt);xcx_native_skell_actor(c,actor,dt);xcx_native_companions_actor(c,actor,dt);XCX_COST_END(XCX_COST_ACTOR_PLAYERS);}
    {XCX_COST_BEGIN;xcx_native_enemies_actor(c,actor,dt);
     xcx_native_enemy_receive_actor(c,actor,dt);XCX_COST_END(XCX_COST_ACTOR_ENEMY);}
    int selected = configured_mode();
    if (!selected) return;
    // The optional one-shot native consumer and read-only master adapter share
    // their own nonblocking guard, independent of party-control contention.
    rt_coop_encounter_native_tick(c,actor,dt);
    rt_coop_encounter_tick(actor,dt);
    rt_coop_enemy_death_observe_tick(actor,dt);
    rt_coop_combat_observe_tick(actor,dt);
    if (atomic_flag_test_and_set_explicit(&busy, memory_order_acquire)) return;
    // Optional read-only selected-enemy observation at this generic preparation
    // boundary. Party control below still excludes non-party actors entirely.
    rt_coop_enemy_boundary_tick(actor,dt,c->sp,c->x[29],c->x[30],c->tpidr);
    // Never wait for another guest thread or recurse through a game call while holding a blocking lock.
    state.calls++;
    int movement = movement_mode();
    unsigned char party[0x54];
    if (!read_at(PARTY, party, sizeof party)) goto done;
    uint64_t actors[SLOT_COUNT] = {0};
    int slot = -1;
    for (int i = 0; i < SLOT_COUNT; i++) {
        uint32_t handle;
        memcpy(&handle, party + 0xc + 0x14*i, 4);
        actors[i] = resolve(handle);
        if (actors[i] && actors[i] == actor) {
            slot = i;
            if (state.handles[i] != handle || state.actors[i] != actor) {
                state.handles[i] = handle;
                state.actors[i] = actor;
                state.ticks[i] = 0;
                if (i == 1) {
                    state.script_actor = 0;
                    state.intent_actor = 0;
                    state.goal_valid = 0;
                    state.sampled_ns = 0;
                }
            }
        }
    }
    if (slot < 0) {
        if (state.calls == 1 || !(state.calls % 30000))
            rt_log("coop actor: hook calls %llu; no matching party handle on this update",
                   (unsigned long long)state.calls);
        goto done;
    }
    float xyz[3];
    uint32_t actor_flags;
    if (!position(actor, xyz) || !read_at(actor + 0xd0, &actor_flags, 4)) goto done;
    state.ticks[slot]++;
    if (state.ticks[slot] == 1 || !(state.ticks[slot] % 120))
        rt_log("coop actor: slot %d handle %08x actor %llx inner %u master %u flags %08x tick %llu dt %.6f xyz %.3f %.3f %.3f",
               slot, state.handles[slot], (unsigned long long)actor, party[0x16 + 0x14*slot],
               party[0x15 + 0x14*slot], actor_flags,
               (unsigned long long)state.ticks[slot], dt, xyz[0], xyz[1], xyz[2]);
    if ((selected == MODE_HOST || selected == MODE_CLIENT) && slot == 0 && party[0x15] && party[0x16] == 1)
        network_local(selected, actor, state.handles[slot], xyz, dt);
    if (slot == 0 && party[0x15] && party[0x16] == 1) {
        observe_world(selected,dt,actor,actors,party);
        if (state.transport && !(state.ticks[0] % 120)) {
            const XcxCoopTransportStats *s=xcx_coop_transport_stats(state.transport);
            rt_log("coop network: stats sent %llu received %llu rejected %llu stale %llu timeouts %llu resets %llu restarts %llu",
                (unsigned long long)s->sent,(unsigned long long)s->received,(unsigned long long)s->rejected,
                (unsigned long long)s->stale,(unsigned long long)s->timeouts,(unsigned long long)s->resets,(unsigned long long)s->restarts);
        }
    }
    if (movement != MOVEMENT_POSE) {
        float leader[3];
        uint64_t component, child;
        if (slot == 1 && movement_actor(actor, xyz, leader, &component, &child, NULL))
            movement_trace(component, child, "after-preparation", state.pre_ticks);
        goto done;
    }
    // A second existing inner actor only. Never drive the leader, Skells, stale handles,
    // distant/unloaded actors, or an actor without its normal movement/model components.
    if ((selected == MODE_SCRIPT || selected == MODE_HOST || selected == MODE_CLIENT) &&
        slot == 1 && actors[0] && actors[0] != actor &&
        party[0x16] == 1 && party[0x2a] == 1 && party[0x15] && !party[0x29] &&
        !(actor_flags & (1u << 16)) && isfinite(dt) && dt > 0 &&
        plat_mem_readable(actor, 0x248) && rt_dispatch_lookup(SET_POSITION)) {
        uint64_t component;
        float leader[3];
        if (read_at(actor + 0x1f0, &component, 8) && component && position(actors[0], leader) &&
            distance2(xyz, leader) < 900.0f) {
            if (selected == MODE_SCRIPT) script(c, actor, xyz, leader);
            else network_remote(c, actor, leader);
        }
    }
done:
    atomic_flag_clear_explicit(&busy, memory_order_release);
}
