"""Opt-in party-actor experiment for the inspected XCX DE 2.0.0 image.

The hooks observe actor preparation, native jump publications and constructed
damage jobs, and submit intent before the separate normal movement update.
Addresses describe the local image; no game code is included.
"""
import hashlib
import os

BUILD_ID = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
NSO_SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'
BASE = 0x7000000000
ENTRY = BASE + 0x1edcc0
END = BASE + 0x1ede90
SITE = BASE + 0x1edd94
PRE_ENTRY = BASE + 0x1f1660
PRE_END = BASE + 0x1f1710
PRE_SITE = BASE + 0x1f16b4
JUMP_START_ENTRY = BASE + 0x20527c
JUMP_START_END = BASE + 0x2052c4
JUMP_START_SITE = BASE + 0x2052ac
JUMP_END_ENTRY = BASE + 0x2052c4
JUMP_END_END = BASE + 0x2052fc
JUMP_END_SITE = BASE + 0x2052e8
COMBAT_ENTRY = BASE + 0x77670
COMBAT_END = BASE + 0x77858
COMBAT_SITE = BASE + 0x77708
SESSION_CONTROLLER_SITE = BASE + 0x45fd84
SESSION_TASK_SITE = BASE + 0xb9f3f8
SESSION_COMPLETION_SITE = BASE + 0x460984
SESSION_SITES = {SESSION_CONTROLLER_SITE: (1, 19), SESSION_TASK_SITE: (2, 0),
                 SESSION_COMPLETION_SITE: (3, 0)}
SESSION_START_SITES = {BASE + 0x3bb5f0: 1, BASE + 0x3bbe90: 0}
SESSION_CONFIG_SITE = BASE + 0x4df2a0
SESSION_SERVICE_SITES = {
    BASE + 0x1231e0: ('xcx_native_world_request_observe', 'coop_native_world_observe.h'),
    BASE + 0xecaf0: ('xcx_native_world_consume_observe', 'coop_native_world_observe.h'),
    BASE + 0xecf90: ('xcx_native_world_cleanup_observe', 'coop_native_world_observe.h'),
    BASE + 0x12354c: ('xcx_native_world_ready_observe', 'coop_native_world_observe.h'),
    BASE + 0x12ca58: ('xcx_native_world_transition_a_observe', 'coop_native_world_observe.h'),
    BASE + 0x12d030: ('xcx_native_world_transition_b_observe', 'coop_native_world_observe.h'),
    BASE + 0x3b5fbc: ('xcx_native_session_start_connection_override', 'coop_native_session_start.h'),
    BASE + 0x1017ce0: ('xcx_local_subscription_override', 'coop_local_subscription.h'),
    BASE + 0x1017e50: ('rt_coop_local_gsm_allocator', 'coop_local_gsm.h'),
    BASE + 0xbef940: ('rt_coop_local_gsm_publish', 'coop_local_gsm.h'),
    BASE + 0x43ebbc: ('xcx_native_players_post_read', 'coop_native_players.h'),
    # Read-only publication witnesses, outside every exclusive load/store.
    BASE + 0xbb1f7c: ('xcx_native_players_property_before', 'coop_native_players.h'),
    BASE + 0xbb2020: ('xcx_native_players_property_delta_after', 'coop_native_players.h'),
    BASE + 0xbb219c: ('xcx_native_players_property_full_after', 'coop_native_players.h'),
    # Type4 vtable +50: original3b0090 post-read, distinct from update +40.
    BASE + 0x43b77c: ('xcx_native_enemy_receive_post_read', 'coop_native_enemy_receive.h'),
    BASE + 0x1feaf0: ('xcx_native_enemy_receive_component', 'coop_native_enemy_receive.h'),
    BASE + 0x1ef7e0: ('xcx_native_enemies_retire_observe', 'coop_native_enemies.h'),
    # Milestone 1 step 3 (read-only): enemy actor creation paths.
    BASE + 0x384c60: ('xcx_native_enemy_spawn_observe', 'coop_native_enemy_spawn_observe.h'),
    BASE + 0xfcc90: ('xcx_native_enemy_create_observe', 'coop_native_enemy_spawn_observe.h'),
    BASE + 0x384bcc: ('xcx_native_enemy_natural_created', 'coop_native_enemy_spawn_observe.h'),
    # The placement path right after its call to 0x384c60 returns (every return, with or without an enemy).
    BASE + 0x384bac: ('xcx_native_enemy_spawn_returned', 'coop_native_enemy_spawn_observe.h'),
    BASE + 0x37f104: ('xcx_native_enemy_natural_pop_check', 'coop_native_enemy_spawn_observe.h'),
    # V273: the original publisher of the action pool in place of its discard; session-state records are not queued.
    BASE + 0x4579b0: ('xcx_native_action_sender_discard', 'coop_native_action_sender.h'),
    BASE + 0x4568d0: ('xcx_native_action_sender_queue', 'coop_native_action_sender.h'),
    # V265 read-only: requested spawners (request, per-frame state, removal of an enemy).
    BASE + 0x3835a4: ('xcx_native_spawner_request_observe', 'coop_native_enemy_spawn_observe.h'),
    # V319 read-only: which Doll heap group a Skell's model set-up asks for.
    BASE + 0x1f8390: ('xcx_native_party_state_observe', 'coop_native_enemy_spawn_observe.h'),
    BASE + 0x383e40: ('xcx_native_spawner_update_observe', 'coop_native_enemy_spawn_observe.h'),
    BASE + 0x382ba0: ('xcx_native_spawner_removal_observe', 'coop_native_enemy_spawn_observe.h'),
    # V281: the condition method of the one host spawner requested for the guest's quest boss.
    BASE + 0x383cd0: ('xcx_native_quest_placement_condition', 'coop_native_quest_placement.h'),
    BASE + 0xbae8b0: ('xcx_native_enemies_unregister_observe', 'coop_native_enemies.h'),
    BASE + 0x1efec0: ('xcx_native_enemies_fade_observe', 'coop_native_enemies.h'),
    BASE + 0x4bd1c: ('xcx_native_enemies_release_observe', 'coop_native_enemies.h'),
    BASE + 0x4cd10: ('xcx_native_enemies_engagement', 'coop_native_enemies.h'),
    BASE + 0x3d980: ('xcx_native_players_resource_probe', 'coop_native_players.h'),
    # V209: Skell network object vtable 0x1c553c8 +0x50 post-read (registry section 11).
    BASE + 0x438580: ('xcx_native_skell_post_read', 'coop_native_skell.h'),
    BASE + 0x1f0650: ('xcx_native_action_produce_observe', 'coop_native_action_observe.h'),
    BASE + 0x456bd8: ('xcx_native_action_publish_observe', 'coop_native_action_observe.h'),
    BASE + 0x456b78: ('xcx_native_enemy_damage_publish_observe', 'coop_native_enemy_damage_observe.h'),
    BASE + 0x3c7890: ('xcx_native_enemy_attack_request_observe', 'coop_native_enemy_attack_observe.h'),
    BASE + 0x4dffc: ('xcx_native_enemy_attack_reserve_observe', 'coop_native_enemy_attack_observe.h'),
    BASE + 0xa2350: ('xcx_native_player_fx_activate_observe', 'coop_native_player_fx_observe.h'),
    BASE + 0xa23d4: ('xcx_native_player_fx_descriptor_observe', 'coop_native_player_fx_observe.h'),
    BASE + 0xa2438: ('xcx_native_player_fx_transform_observe', 'coop_native_player_fx_observe.h'),
    BASE + 0xa0ef4: ('xcx_native_player_fx_projectile_observe', 'coop_native_player_fx_observe.h'),
    BASE + 0xa2610: ('xcx_native_player_fx_effect_observe', 'coop_native_player_fx_observe.h'),
    BASE + 0x1cc8f4: ('xcx_native_player_heal_observe', 'coop_native_player_heal_observe.h'),
    # Before LDAXRB, never between the original exclusive load/store.
    BASE + 0xbafcc0: ('xcx_native_peer_fault_bafcc0_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbafd30: ('xcx_native_peer_fault_bafd30_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbafd80: ('xcx_native_peer_fault_bafd80_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbb05f0: ('xcx_native_peer_fault_bb05f0_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbea120: ('xcx_native_peer_fault_bea120_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbea710: ('xcx_native_peer_fault_bea710_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbeb000: ('xcx_native_peer_fault_beb000_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbeb3f0: ('xcx_native_peer_fault_beb3f0_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xbeb650: ('xcx_native_peer_fault_beb650_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xc04340: ('xcx_native_peer_fault_c04340_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xc04440: ('xcx_native_peer_fault_c04440_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xc04490: ('xcx_native_peer_fault_c04490_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xc044e0: ('xcx_native_peer_fault_c044e0_observe', 'coop_native_peer_fault_observe.h'),
    BASE + 0xc076b0: ('xcx_native_peer_fault_c076b0_observe', 'coop_native_peer_fault_observe.h'),
    # Entry of the original pause manager setter (mask, on); observer and
    # optional co-op category filter, the original always runs.
    BASE + 0xf30e0: ('xcx_native_pause_observe', 'coop_native_pause_observe.h'),
    # Entry of the original pause profile request (profile, mask, on).
    BASE + 0x41e638: ('xcx_native_pause_request_observe', 'coop_native_pause_observe.h'),
    # V187 coordinated fast travel: session-ready predicate (host fast-travel
    # check term only) and the original warp (records host fast travels).
    BASE + 0x45e710: ('xcx_native_fast_travel_session_check', 'coop_native_fast_travel.h'),
    # V362 Active Members for the host: the member state question 0x1f8254
    # (answered only for 0xf17b8's party slot 1 call).
    BASE + 0x1f8254: ('xcx_native_companions_member_free', 'coop_native_companions.h'),
    # V374 experiment: a player object's movement input setter.
    BASE + 0x43e670: ('xcx_native_companions_follower_input', 'coop_native_companions.h'),
    BASE + 0x128bc0: ('xcx_native_fast_travel_warp_observe', 'coop_native_fast_travel.h'),
    # V239 kill rewards (read-only observers; the adapter itself is the
    # 0x45e710 hook above): the enemy death handler's reward preamble, the
    # drop event. (No site inside 0x6b050: the setup's experience cheats patch
    # 0x6b30c there, and a patched function cannot carry a hook.)
    BASE + 0x1a4204: ('xcx_native_rewards_death_observe', 'coop_native_rewards.h'),
    BASE + 0x1a59d4: ('xcx_native_rewards_drop_observe', 'coop_native_rewards.h'),
    BASE + 0x1a4164: ('xcx_native_rewards_final_observe', 'coop_native_rewards.h'),
    BASE + 0x1d32a4: ('xcx_native_rewards_rate_observe', 'coop_native_rewards.h'),
    # V249 readouts: the "enemy defeated" broadcast and the quest manager's receiver of it.
    BASE + 0xef690: ('xcx_native_quest_broadcast_observe', 'coop_native_rewards.h'),
    BASE + 0xd58a0: ('xcx_native_quest_kill_observe', 'coop_native_rewards.h'),
    BASE + 0xd0c30: ('xcx_native_quest_update_observe', 'coop_native_rewards.h'),
    # V251: the death handler's copy test in front of its enemy-defeated broadcast.
    BASE + 0x1a424c: ('xcx_native_quest_copy_announce', 'coop_native_rewards.h'),
    # V197 diagnostic: the game's flag setter (quest/scenario flags).
    BASE + 0xc94a0: ('xcx_native_flag_observe', 'coop_native_fast_travel.h'),
    # V196: the placement path's post-spawn setup, skipped for a bound host copy.
    BASE + 0x384f70: ('xcx_native_enemy_receive_placement_setup', 'coop_native_enemy_receive.h'),
    # V188 diagnostic (read-only): the stages of the fast-travel availability
    # check 0x562be0 and the conditions of its "not now" list 0xf0b44.
    BASE + 0x562be0: ('xcx_native_fast_travel_probe_562be0', 'coop_native_fast_travel.h'),
    BASE + 0x562bfc: ('xcx_native_fast_travel_probe_562bfc', 'coop_native_fast_travel.h'),
    BASE + 0x562c94: ('xcx_native_fast_travel_probe_562c94', 'coop_native_fast_travel.h'),
    BASE + 0x562cb4: ('xcx_native_fast_travel_probe_562cb4', 'coop_native_fast_travel.h'),
    BASE + 0x562cb8: ('xcx_native_fast_travel_probe_562cb8', 'coop_native_fast_travel.h'),
    BASE + 0x562cc4: ('xcx_native_fast_travel_probe_562cc4', 'coop_native_fast_travel.h'),
    BASE + 0x562bbc: ('xcx_native_fast_travel_probe_562bbc', 'coop_native_fast_travel.h'),
    BASE + 0x562d20: ('xcx_native_fast_travel_probe_562d20', 'coop_native_fast_travel.h'),
    BASE + 0xf0b70: ('xcx_native_fast_travel_probe_f0b70', 'coop_native_fast_travel.h'),
    BASE + 0xf0b7c: ('xcx_native_fast_travel_probe_f0b7c', 'coop_native_fast_travel.h'),
    BASE + 0xf0b88: ('xcx_native_fast_travel_probe_f0b88', 'coop_native_fast_travel.h'),
    BASE + 0xf0b94: ('xcx_native_fast_travel_probe_f0b94', 'coop_native_fast_travel.h'),
    BASE + 0xf0b9c: ('xcx_native_fast_travel_probe_f0b9c', 'coop_native_fast_travel.h'),
    BASE + 0xf0ba4: ('xcx_native_fast_travel_probe_f0ba4', 'coop_native_fast_travel.h'),
    BASE + 0xf0bbc: ('xcx_native_fast_travel_probe_f0bbc', 'coop_native_fast_travel.h'),
    BASE + 0xf0c08: ('xcx_native_fast_travel_probe_f0c08', 'coop_native_fast_travel.h'),
    BASE + 0xf0c18: ('xcx_native_fast_travel_probe_f0c18', 'coop_native_fast_travel.h'),
    BASE + 0xf0c30: ('xcx_native_fast_travel_probe_f0c30', 'coop_native_fast_travel.h'),
    BASE + 0xf0c44: ('xcx_native_fast_travel_probe_f0c44', 'coop_native_fast_travel.h'),
    BASE + 0xf0c60: ('xcx_native_fast_travel_probe_f0c60', 'coop_native_fast_travel.h'),
    BASE + 0xf0c68: ('xcx_native_fast_travel_probe_f0c68', 'coop_native_fast_travel.h'),
    BASE + 0xf0c88: ('xcx_native_fast_travel_probe_f0c88', 'coop_native_fast_travel.h'),
    BASE + 0xf0c74: ('xcx_native_fast_travel_probe_f0c74', 'coop_native_fast_travel.h'),
}
CONTRACTS = ((SITE, ENTRY, END), (PRE_SITE, PRE_ENTRY, PRE_END),
             (BASE + 0x1231e0, BASE + 0x1231e0, BASE + 0x123468),
             (BASE + 0xecaf0, BASE + 0xecaf0, BASE + 0xeccd8),
             (BASE + 0xecf90, BASE + 0xecf90, BASE + 0xed17c),
             (BASE + 0x12354c, BASE + 0x123530, BASE + 0x123578),
             (BASE + 0x12ca58, BASE + 0x12ca58, BASE + 0x12d030),
             (BASE + 0x12d030, BASE + 0x12d030, BASE + 0x12ebe4),
             (JUMP_START_SITE, JUMP_START_ENTRY, JUMP_START_END),
             (JUMP_END_SITE, JUMP_END_ENTRY, JUMP_END_END),
             (COMBAT_SITE, COMBAT_ENTRY, COMBAT_END),
             (SESSION_CONTROLLER_SITE, BASE + 0x45fd50, BASE + 0x45feb0),
             (SESSION_TASK_SITE, BASE + 0xb9f3f8, BASE + 0xb9f450),
             (SESSION_COMPLETION_SITE, BASE + 0x460984, BASE + 0x4609e8),
             (BASE + 0x3bb5f0, BASE + 0x3bb5f0, BASE + 0x3bbe90),
             (BASE + 0x3bbe90, BASE + 0x3bbe90, BASE + 0x3bc6b0),
             (SESSION_CONFIG_SITE, BASE + 0x4df2a0, BASE + 0x4df2bc),
             (BASE + 0x3b5fbc, BASE + 0x3b5fbc, BASE + 0x3b5fc4),
             (BASE + 0x1017ce0, BASE + 0x1017ce0, BASE + 0x1017e50),
             (BASE + 0x1017e50, BASE + 0x1017e50, BASE + 0x1017e64),
             (BASE + 0xbef940, BASE + 0xbef940, BASE + 0xbefd40),
             (BASE + 0x43ebbc, BASE + 0x43ebbc, BASE + 0x43ec8c),
             (BASE + 0x43b77c, BASE + 0x43b77c, BASE + 0x43b7a4),
             (BASE + 0x1feaf0, BASE + 0x1feaf0, BASE + 0x1febb0),
             (BASE + 0x1ef7e0, BASE + 0x1ef7e0, BASE + 0x1ef8c0),
             (BASE + 0xbae8b0, BASE + 0xbae8b0, BASE + 0xbae950),
             (BASE + 0x1efec0, BASE + 0x1efec0, BASE + 0x1f0234),
             (BASE + 0x4bd1c, BASE + 0x4bc38, BASE + 0x4bde0),
             (BASE + 0x4cd10, BASE + 0x4c71c, BASE + 0x4cfe0),
             (BASE + 0x3d980, BASE + 0x3d980, BASE + 0x3ddc4),
             (BASE + 0x438580, BASE + 0x438580, BASE + 0x438650),
             (BASE + 0x1f0650, BASE + 0x1f0650, BASE + 0x1f0700),
             (BASE + 0x456bd8, BASE + 0x456bd8, BASE + 0x456c40),
             (BASE + 0x456b78, BASE + 0x456b78, BASE + 0x456bd8),
             (BASE + 0x3c7890, BASE + 0x3c7860, BASE + 0x3c78c0),
             (BASE + 0x4dffc, BASE + 0x4dfc0, BASE + 0x4e13c),
             (BASE + 0xa2350, BASE + 0xa2350, BASE + 0xa26b0),
             (BASE + 0xa23d4, BASE + 0xa2350, BASE + 0xa26b0),
             (BASE + 0xa2438, BASE + 0xa2350, BASE + 0xa26b0),
             (BASE + 0xa2610, BASE + 0xa2350, BASE + 0xa26b0),
             (BASE + 0xa0ef4, BASE + 0xa0ebc, BASE + 0xa109c),
             (BASE + 0x1cc8f4, BASE + 0x1cc8f4, BASE + 0x1cc92c),
             (BASE + 0xbafcc0, BASE + 0xbaf440, BASE + 0xbafe20),
             (BASE + 0xbafd30, BASE + 0xbaf440, BASE + 0xbafe20),
             (BASE + 0xbafd80, BASE + 0xbaf440, BASE + 0xbafe20),
             (BASE + 0xbb05f0, BASE + 0xbb0350, BASE + 0xbb0664),
             (BASE + 0xbea120, BASE + 0xbe9fb0, BASE + 0xbea180),
             (BASE + 0xbea710, BASE + 0xbea5e0, BASE + 0xbeaac0),
             (BASE + 0xbeb000, BASE + 0xbeae20, BASE + 0xbeb050),
             (BASE + 0xbeb3f0, BASE + 0xbeb240, BASE + 0xbeb480),
             (BASE + 0xbeb650, BASE + 0xbeb480, BASE + 0xbeb6a8),
             (BASE + 0xc04340, BASE + 0xc03fd0, BASE + 0xc04510),
             (BASE + 0xc04440, BASE + 0xc03fd0, BASE + 0xc04510),
             (BASE + 0xc04490, BASE + 0xc03fd0, BASE + 0xc04510),
             (BASE + 0xc044e0, BASE + 0xc03fd0, BASE + 0xc04510),
             (BASE + 0xc076b0, BASE + 0xc075a0, BASE + 0xc07714),
             (BASE + 0xf30e0, BASE + 0xf30e0, BASE + 0xf31e4),
             (BASE + 0x41e638, BASE + 0x41e638, BASE + 0x41e8c8),
             (BASE + 0x384c60, BASE + 0x384c60, BASE + 0x384f70),
             (BASE + 0xfcc90, BASE + 0xfcc90, BASE + 0xfd4b4),
             (BASE + 0x384bcc, BASE + 0x384aa0, BASE + 0x384c60),
             (BASE + 0x384bac, BASE + 0x384aa0, BASE + 0x384c60),
             (BASE + 0x37f104, BASE + 0x37f104, BASE + 0x37f400),
             (BASE + 0x45e710, BASE + 0x45e710, BASE + 0x45e818),
             (BASE + 0x128bc0, BASE + 0x128bc0, BASE + 0x128dcc),
             (BASE + 0x384f70, BASE + 0x384f70, BASE + 0x385310),
             (BASE + 0xc94a0, BASE + 0xc94a0, BASE + 0xc96d0),
             (BASE + 0x562be0, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562bfc, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562c94, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562cb4, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562cb8, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562cc4, BASE + 0x562be0, BASE + 0x562d0c),
             (BASE + 0x562bbc, BASE + 0x562ba8, BASE + 0x562be0),
             (BASE + 0x562d20, BASE + 0x562d0c, BASE + 0x562d30),
             (BASE + 0xf0b70, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0b7c, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0b88, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0b94, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0b9c, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0ba4, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0bbc, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c08, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c18, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c30, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c44, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c60, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c68, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c88, BASE + 0xf0b44, BASE + 0xf0cb0),
             (BASE + 0xf0c74, BASE + 0xf0b44, BASE + 0xf0cb0))
CONTRACTS += tuple((BASE + site, BASE + 0xbb1d70, BASE + 0xbb2260)
                   for site in (0xbb1f7c, 0xbb2020, 0xbb219c))
# V239 reward observers: the enemy actor's event handler (death case and its
# drop event).
CONTRACTS += ((BASE + 0x1a4204, BASE + 0x1a39e0, BASE + 0x1a6008),
              (BASE + 0x1a59d4, BASE + 0x1a39e0, BASE + 0x1a6008),
              (BASE + 0x1a4164, BASE + 0x1a39e0, BASE + 0x1a6008),
              (BASE + 0x1d32a4, BASE + 0x1d32a4, BASE + 0x1d32b4),
              (BASE + 0xef690, BASE + 0xef690, BASE + 0xef7a8),
              (BASE + 0xd58a0, BASE + 0xd58a0, BASE + 0xd5c74),
              (BASE + 0xd0c30, BASE + 0xd0c30, BASE + 0xd0d50),
              (BASE + 0x1a424c, BASE + 0x1a39e0, BASE + 0x1a6008))
# V273 action sender.
CONTRACTS += ((BASE + 0x4579b0, BASE + 0x4579b0, BASE + 0x457a60),
              (BASE + 0x4568d0, BASE + 0x4568d0, BASE + 0x456b78))
# V265 read-only spawner observers.
CONTRACTS += ((BASE + 0x3835a4, BASE + 0x3835a4, BASE + 0x383630),
              (BASE + 0x383e40, BASE + 0x383e40, BASE + 0x384710),
              (BASE + 0x382ba0, BASE + 0x382ba0, BASE + 0x382ff0))
# V319 read-only Doll heap group getter.
CONTRACTS += ((BASE + 0x1f8390, BASE + 0x1f8390, BASE + 0x1f8470),)
# V281 spawner condition method.
CONTRACTS += ((BASE + 0x383cd0, BASE + 0x383cd0, BASE + 0x383d40),)
# V362 member state question.
CONTRACTS += ((BASE + 0x1f8254, BASE + 0x1f8254, BASE + 0x1f8278),)
# V374 movement input setter.
CONTRACTS += ((BASE + 0x43e670, BASE + 0x43e670, BASE + 0x43e708),)
# Diagnostic build only. The original pause and turn instructions run without callbacks.
OFFLINE_OPENING = os.environ.get('XCX_BUILD_OFFLINE_OPENING') == '1'
# V455 (user's V454 session 2026-11-27: the host loaded its save in the field, pressed Begin, and the guest saw
# no enemy until the first fast travel). With the staged opening every hook waits for the connection
# (gen.py, "delayed"), also the two that only write down, on the host, each enemy a placement creates locally
# (runtime/coop_native_enemies.c xcx_native_enemies_natural_create and _natural_created: the placement's
# bank, ordinal, data and scale, which the later sharing hands to the original 0x443de8). The enemies that
# stood in the host's world before Begin were therefore never in that table and never shared (the same in
# the V385 and V387 sessions). These two sites send nothing, call nothing in the game and change no game
# state; they run from the start. Every other site stays delayed, so nothing of the session exists before
# Begin (the independent start that the new-game opening needs is unchanged).
BOOKKEEPING_SITES = {BASE + 0xfcc90, BASE + 0x384bcc}
OPENING_TRACE = os.environ.get('XCX_BUILD_OPENING_TRACE') == '1'
# V384: a closed window's pane keeps a reference to its layout resource until the pane is destroyed
# (runtime/coop_native_enemy_spawn_observe.c, xcx_opening_wrapper_release and xcx_opening_destroy). In every build.
SESSION_SERVICE_SITES[BASE + 0x914fa0] = ('xcx_opening_wrapper_release', 'coop_native_enemy_spawn_observe.h')
SESSION_SERVICE_SITES[BASE + 0xa2fac0] = ('xcx_opening_destroy', 'coop_native_enemy_spawn_observe.h')
CONTRACTS += ((BASE + 0x914fa0, BASE + 0x914fa0, BASE + 0x9150bc), (BASE + 0xa2fac0, BASE + 0xa2fac0, BASE + 0xa2fbd0))
# V430: the behaviour tasks' movement call for an actor (runtime/coop_native_companions.c, xcx_native_companions_behaviour_move). In every build.
SESSION_SERVICE_SITES[BASE + 0x1ee8ec] = ('xcx_native_companions_behaviour_move', 'coop_native_companions.h')
CONTRACTS += ((BASE + 0x1ee8ec, BASE + 0x1ee8ec, BASE + 0x1eed2c),)
# V448 read-only: the Skell component's common event handler (runtime/coop_native_companions.c, xcx_native_companions_skell_event).
SESSION_SERVICE_SITES[BASE + 0x196400] = ('xcx_native_companions_skell_event', 'coop_native_companions.h')
CONTRACTS += ((BASE + 0x196400, BASE + 0x196400, BASE + 0x1982dc),)
# V451: the component's local event queue call (runtime/coop_native_companions.c, xcx_native_companions_skell_local_event). In every build.
SESSION_SERVICE_SITES[BASE + 0x1fdbfc] = ('xcx_native_companions_skell_local_event', 'coop_native_companions.h')
CONTRACTS += ((BASE + 0x1fdbfc, BASE + 0x1fdbfc, BASE + 0x1fdd08),)
# V465: a lift gimmick's message receiver and its per-frame update (runtime/coop_native_field_gimmick.c). In every build.
SESSION_SERVICE_SITES[BASE + 0x38f480] = ('xcx_native_field_gimmick_receive', 'coop_native_field_gimmick.h')
SESSION_SERVICE_SITES[BASE + 0x38ec9c] = ('xcx_native_field_gimmick_update', 'coop_native_field_gimmick.h')
CONTRACTS += ((BASE + 0x38f480, BASE + 0x38f480, BASE + 0x38f5a0), (BASE + 0x38ec9c, BASE + 0x38ec9c, BASE + 0x38ecf4))
# V454: the set-target routine, for the behaviour request receiver's call on a received follower's Skell (runtime/coop_native_companions.c, xcx_native_companions_copy_target). In every build.
SESSION_SERVICE_SITES[BASE + 0x1ef3fc] = ('xcx_native_companions_copy_target', 'coop_native_companions.h')
CONTRACTS += ((BASE + 0x1ef3fc, BASE + 0x1ef3fc, BASE + 0x1ef5fc),)
# The push onto an action object's 100-entry request list (main+0x248b30) has no bounds check, and a paused world
# never drains the list while the session keeps posting to it: the 101st request wrote past the object into a
# follower's animation array (coop_native_companions.c xcx_native_companions_request_guard).
SESSION_SERVICE_SITES[BASE + 0x248b30] = ('xcx_native_companions_request_guard', 'coop_native_companions.h')
CONTRACTS += ((BASE + 0x248b30, BASE + 0x248b30, BASE + 0x248b9c),)
# Online co-op: the other player's minimap icon as a recolored, turned player arrow, right after the minimap's party
# updater; the site is the entry of the next per-frame updater, called with the same minimap HUD in x0
# (runtime/coop_map_markers.c, xcx_coop_map_markers_minimap). In every build; it waits for the session like the rest.
SESSION_SERVICE_SITES[BASE + 0x883220] = ('xcx_coop_map_markers_minimap', 'coop_map_markers.h')
CONTRACTS += ((BASE + 0x883220, BASE + 0x883220, BASE + 0x883710),)
# Online co-op: the other player's marker on the map screen, beside the player's own: made and moved at the entry of
# the map view's per-frame update of the player's marker, released at the entry of the view's marker clearing and of
# its dtor (runtime/coop_map_markers.c, xcx_coop_map_markers_map and _map_teardown). In every build. The two release
# sites do not wait for the session: they do nothing unless the first site made a marker on that very view, and then
# they must run whatever became of the session, or the marker's layout would outlive the view.
SESSION_SERVICE_SITES[BASE + 0x7ac138] = ('xcx_coop_map_markers_map', 'coop_map_markers.h')
SESSION_SERVICE_SITES[BASE + 0x7a6e10] = ('xcx_coop_map_markers_map_teardown', 'coop_map_markers.h')
SESSION_SERVICE_SITES[BASE + 0x7a56d0] = ('xcx_coop_map_markers_map_teardown', 'coop_map_markers.h')
BOOKKEEPING_SITES |= {BASE + 0x7a6e10, BASE + 0x7a56d0}
CONTRACTS += ((BASE + 0x7ac138, BASE + 0x7ac138, BASE + 0x7ac378), (BASE + 0x7a6e10, BASE + 0x7a6e10, BASE + 0x7a7680),
              (BASE + 0x7a56d0, BASE + 0x7a56d0, BASE + 0x7a5bb0))
# Online co-op, "Request fast travel": the entry of the map screen's Fast Travel action (x0 = the action object,
# w1 = the destination), where the travel is held behind the game's own choice window: alone, with the party or not
# at all (runtime/coop_travel_request_ui.c, xcx_coop_travel_ui_map_confirm). In every build.
SESSION_SERVICE_SITES[BASE + 0x7bb5a4] = ('xcx_coop_travel_ui_map_confirm', 'coop_travel_request_ui.h')
CONTRACTS += ((BASE + 0x7bb5a4, BASE + 0x7bb5a4, BASE + 0x7bb674),)
# The same feature: the entries of the menus' two pad readers the choice window's input (main+0x8cd234) calls, new
# presses and repeating presses. While that window is ours the game itself gets no input, and these two calls of the
# window are answered from the pad (runtime/coop_travel_request_ui.c, xcx_coop_travel_ui_pad_reader). In every build.
SESSION_SERVICE_SITES[BASE + 0x40b93c] = ('xcx_coop_travel_ui_pad_reader', 'coop_travel_request_ui.h')
SESSION_SERVICE_SITES[BASE + 0x40ba84] = ('xcx_coop_travel_ui_pad_reader', 'coop_travel_request_ui.h')
CONTRACTS += ((BASE + 0x40b93c, BASE + 0x40b93c, BASE + 0x40b9e0), (BASE + 0x40ba84, BASE + 0x40ba84, BASE + 0x40bb30))
# V411 read-only, trace builds only: the animation play routine, for party members' network copies.
if not OPENING_TRACE:
    SESSION_SERVICE_SITES[BASE + 0x331e0] = ('xcx_native_anim_play_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x331e0, BASE + 0x331e0, BASE + 0x3325c),)
    SESSION_SERVICE_SITES[BASE + 0x4c64c] = ('xcx_native_agent_stop_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x4c64c, BASE + 0x4c64c, BASE + 0x4c694),)
    SESSION_SERVICE_SITES[BASE + 0x24a648] = ('xcx_native_object_setter_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x24a648, BASE + 0x24a648, BASE + 0x24a660),)
    SESSION_SERVICE_SITES[BASE + 0x2219f0] = ('xcx_native_object_sampler_observe', 'coop_native_enemy_spawn_observe.h')
    SESSION_SERVICE_SITES[BASE + 0x2490e0] = ('xcx_native_object_update_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x2219f0, BASE + 0x2219f0, BASE + 0x221d78), (BASE + 0x2490e0, BASE + 0x2490e0, BASE + 0x249250))
    SESSION_SERVICE_SITES[BASE + 0x183fc0] = ('xcx_native_part_setter_a_observe', 'coop_native_enemy_spawn_observe.h')
    SESSION_SERVICE_SITES[BASE + 0x1841d0] = ('xcx_native_part_setter_b_observe', 'coop_native_enemy_spawn_observe.h')
    SESSION_SERVICE_SITES[BASE + 0x1848c0] = ('xcx_native_part_setter_c_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x183fc0, BASE + 0x183fc0, BASE + 0x1841d0), (BASE + 0x1841d0, BASE + 0x1841d0, BASE + 0x184360), (BASE + 0x1848c0, BASE + 0x1848c0, BASE + 0x184d00))
    SESSION_SERVICE_SITES[BASE + 0x24a1b0] = ('xcx_native_anim_event_observe', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0x24a1b0, BASE + 0x24a1b0, BASE + 0x24a270),)
if OPENING_TRACE:
    omitted = {BASE + off for off in (0xf30e0, 0x41e638, 0x1f8390)}
    CONTRACTS = tuple(contract for contract in CONTRACTS if contract[0] not in omitted)
    SESSION_SERVICE_SITES[BASE + 0xa2f76c] = ('xcx_opening_construct', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0xa2f76c, BASE + 0xa2f76c, BASE + 0xa2f7ec),)
    SESSION_SERVICE_SITES[BASE + 0xa32824] = ('xcx_opening_replace', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0xa32824, BASE + 0xa32824, BASE + 0xa32a30),)
    SESSION_SERVICE_SITES[BASE + 0xa2fca4] = ('xcx_opening_delete', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0xa2fca4, BASE + 0xa2fca4, BASE + 0xa2fcd0),)
    SESSION_SERVICE_SITES[BASE + 0xa31e20] = ('xcx_opening_update', 'coop_native_enemy_spawn_observe.h')
    CONTRACTS += ((BASE + 0xa31e20, BASE + 0xa31e20, BASE + 0xa31f94),)

SITES = tuple(site for site, _, _ in CONTRACTS)
# Check both post-publication instructions and the preceding direct calls.
WORDS = {0x1f16b4: 0xf9400008, 0x1edd94: 0xa9432668,
         0x1231e0: 0xd10203ff, 0xecaf0: 0xa9bc7bfd, 0xecf90: 0xa9bd7bfd,
         0x12354c: 0x360000e0, 0x12ca58: 0xd101c3ff, 0x12d030: 0xd102c3ff,
         0x2052a8: 0x97ffacea, 0x2052ac: 0x52800020,
         0x2052e4: 0x97ffacdb, 0x2052e8: 0xf100027f,
         0x77708: 0x97ffe318,
         0x45fd80: 0x9401f5c0, 0x45fd84: 0xf9487a60,
         0xb9f3f8: 0xa9be7bfd, 0x460984: 0xa9bd7bfd,
         0x3bb5f0: 0xd10343ff, 0x3bbe90: 0xd10343ff,
         0x4df2a0: 0xa9bf7bfd, 0x1017ce0: 0xd10143ff,
         0x1017e50: 0xf9400008, 0xbef940: 0xd10403ff,
         0x3b5fbc: 0xf9404000, 0x43ebbc: 0xd100c3ff,
         0x3d980: 0xa9ba7bfd, 0x43b77c: 0x3944a008, 0x1feaf0: 0xa9bd7bfd,
         0x438580: 0xd100c3ff,
         0x1ef7e0: 0xd10103ff, 0xbae8b0: 0xd100c3ff, 0x1efec0: 0xd10103ff,
         0x4bd18: 0x940001a4, 0x4bd1c: 0xb9022260,
         0x4cd0c: 0x940014d1, 0x4cd10: 0xb9402e68,
         0x1f0650: 0xd10143ff, 0x456bd8: 0xd000cd29, 0x456b78: 0xd000cd28,
         0x3c788c: 0x97f21078, 0x3c7890: 0xf940f000,
         0x4dff8: 0x941041c6, 0x4dffc: 0x36000940,
         0xa2350: 0xfc190fea, 0xa23d0: 0x97ffe770, 0xa23d4: 0x394777e8,
         0xa2434: 0x97fffb1a, 0xa2438: 0x3607fee0,
         0xa0ef0: 0x97feff3b, 0xa0ef4: 0xb4000700,
         0xa260c: 0x97fffafd, 0xa2610: 0xf9008e60,
         0x1cc8f4: 0x7100085f,
         0xbafcc0: 0x085ffd1f, 0xbafcc4: 0x080afd09, 0xbafcc8: 0x35ffffca,
         0xbafd30: 0x085ffd1f, 0xbafd34: 0x080afd09, 0xbafd38: 0x35ffffca,
         0xbafd80: 0x085ffd1f, 0xbafd84: 0x080afd09, 0xbafd88: 0x35ffffca,
         0xbb05f0: 0x085ffd1f, 0xbb05f4: 0x080afd09, 0xbb05f8: 0x35ffffca,
         0xbea120: 0x085ffd1f, 0xbea124: 0x080afd09, 0xbea128: 0x35ffffca,
         0xbea710: 0x085ffd1f, 0xbea714: 0x080afd09, 0xbea718: 0x35ffffca,
         0xbeb000: 0x085ffd1f, 0xbeb004: 0x080afd09, 0xbeb008: 0x35ffffca,
         0xbeb3f0: 0x085ffd1f, 0xbeb3f4: 0x080afd09, 0xbeb3f8: 0x35ffffca,
         0xbeb650: 0x085ffd1f, 0xbeb654: 0x080afd09, 0xbeb658: 0x35ffffca,
         0xc04340: 0x085ffd1f, 0xc04344: 0x080afd09, 0xc04348: 0x35ffffca,
         0xc04440: 0x085ffd1f, 0xc04444: 0x080afd09, 0xc04448: 0x35ffffca,
         0xc04490: 0x085ffd1f, 0xc04494: 0x080afd09, 0xc04498: 0x35ffffca,
         0xc044e0: 0x085ffd1f, 0xc044e4: 0x080afd09, 0xc044e8: 0x35ffffca,
         0xc076b0: 0x085ffd1f, 0xc076b4: 0x080afd09, 0xc076b8: 0x35ffffca}


WORDS.update({0xbb1f78: 0xd63f0100, 0xbb1f7c: 0xa9446297,
              0xbb201c: 0x94001411, 0xbb2020: 0xf85f83b6,
              0xbb2198: 0x940010c2, 0xbb219c: 0xf85f83b6})
# Milestone 1 step 3: entries of the scripted spawn and the local enemy creator.
WORDS.update({0x384c60: 0xd10283ff, 0xfcc90: 0xa9ba7bfd, 0x384bc8: 0x940000ea, 0x384bcc: 0x14000002, 0x37f104: 0x79455428})
WORDS.update({0x384bac: 0xaa0003f8})   # mov x24, x0 after the placement path's call to 0x384c60
# V187: the hooked entries and the call sites the fast-travel callbacks identify
# by return address (f0b44's session term and its 0x562be0 call; 0x562ba8's warp).
WORDS.update({0x45e710: 0xa9bd7bfd, 0x128bc0: 0xd10283ff, 0xf0b44: 0xd100c3ff, 0xf0b48: 0xa9017bfd,
              0xf0c10: 0x940db6c0, 0xf0c14: 0x37000300, 0x562cb4: 0x97ee37a4, 0x562cb8: 0x3607fd20,
              0x562bcc: 0x97ef17fd, 0x562bd0: 0x12000280})
# V190: the per-frame fast-travel state 0x4162a8 -> 0xf0cb0 (bl at 0x4162d8,
# return 0x4162dc), which tail-calls 0xf0b44 at 0xf0d60.
WORDS.update({0x4162d8: 0x97f36a76, 0x4162dc: 0x12000008, 0xf0d60: 0x17ffff79})
# Return to Skell: 0xf16b0 calls 0xf0b44 at 0xf16bc (return 0xf16c0).
WORDS.update({0xf16bc: 0x97fffd22, 0xf16c0: 0x36000500})
WORDS.update({0xc94a0: 0xf000f649})
# V239 reward observer sites.
WORDS.update({0x1a4204: 0x9000dd88, 0x1a59d4: 0x52800e41, 0x1a4164: 0xf9400a60, 0x1d32a4: 0xbd7cf801, 0xef690: 0xd000e328, 0xd58a0: 0xd10403ff, 0xd0c30: 0xa9bb7bfd, 0x1a424c: 0x373000e8})
# V196: 0x384f70 entry and the placement path's call to it.
WORDS.update({0x384f70: 0xb40014a0, 0x384bc8: 0x940000ea, 0x384bcc: 0x14000002})
WORDS.update({0x3835a4: 0x394ab008, 0x383e40: 0xd10543ff, 0x382ba0: 0xd101c3ff})
WORDS.update({0x4579b0: 0xa9bd7bfd, 0x4568d0: 0xa9bc7bfd})
WORDS.update({0x1f8390: 0x6dbd23e9})
WORDS.update({0x331e0: 0xb95c4009})
WORDS.update({0x1ee8ec: 0xd10183ff})
WORDS.update({0x4c64c: 0xa9be7bfd})
WORDS.update({0x24a648: 0x394bc408})
WORDS.update({0x2219f0: 0xd102c3ff, 0x2490e0: 0x39408008})
WORDS.update({0x183fc0: 0x6dbc23e9, 0x1841d0: 0xd10183ff, 0x1848c0: 0xd101c3ff})
WORDS.update({0x24a1b0: 0xa9bc7bfd})
WORDS.update({0x383cd0: 0xa9be7bfd})
# V188 fast-travel probe sites.
WORDS.update({0x562be0: 0xd100c3ff, 0x562bfc: 0x360003e0, 0x562c94: 0xf000c488, 0x562cb4: 0x97ee37a4, 0x562cb8: 0x3607fd20, 0x562cc4: 0x36000160, 0x562bbc: 0x2a0003f4, 0x562d20: 0xa9417bfd, 0xf0b70: 0x52808000, 0xf0b7c: 0x52800040, 0xf0b88: 0x52800100, 0xf0b94: 0x940a760a, 0xf0b9c: 0x97ff696e, 0xf0ba4: 0xb000f508, 0xf0bbc: 0x910023e8, 0xf0c08: 0x940dbd51, 0xf0c18: 0x9000f528, 0xf0c30: 0xf9400288, 0xf0c44: 0xb000e828, 0xf0c60: 0x97fffedf, 0xf0c68: 0x940a5c13, 0xf0c88: 0x940173ec, 0xf0c74: 0xa9424ff4})


def validate(mod, raw):
    if mod.name != 'main' or mod.base != BASE or mod.nso.build_id != BUILD_ID:
        raise ValueError('Co-op hook: unsupported module, layout or build ID')
    if hashlib.sha256(raw).hexdigest() != NSO_SHA256:
        raise ValueError('Co-op hook: unsupported main NSO hash')
    for off, word in WORDS.items():
        if mod.word(BASE + off) != word:
            raise ValueError(f'Co-op hook: original instruction mismatch at main+{off:#x}')


# Patch sites of the recomp itself that lie inside a function with a co-op hook and are known not to meet it.
# 0.1.22's mesh guard (XCX_MESH_GUARD, recomp/patches-upd.txt) replaces two instructions of the pane's first update
# main+0xa31e20 at +0x34 and +0x38; the opening trace's hook there is on the entry instruction and only reads x0.
PATCHES_BESIDE_HOOKS = {0xa31e54: 0xa31e20, 0xa31e58: 0xa31e20}


def validate_patches(table):
    for off in table.sites.get('main', {}):
        if any(entry - BASE <= off < end - BASE and PATCHES_BESIDE_HOOKS.get(off) != site - BASE
               for site, entry, end in CONTRACTS):
            raise ValueError('Co-op hook: overlapping actor or jump-wrapper patch')
# V362 member state question.
WORDS.update({0x1f8254: 0xa9bf7bfd})
# V374 movement input setter.
WORDS.update({0x43e670: 0xbd418c02})

if OPENING_TRACE:
    WORDS.update({10680172: 2847833085, 10692644: 4229697512, 10681024: 2847767549, 10681508: 2847833085, 10690080: 3506553855})
# V384 pane resource hold.
WORDS.update({0x914fa0: 0xa9be7bfd, 0xa2fac0: 0xa9bd7bfd})
WORDS.update({0x248b30: 0xb9a16408})
# The minimap updater after the party updater (runtime/coop_map_markers.c).
WORDS.update({0x883220: 0xd10243ff})
# The map view's player marker update, marker clearing and dtor (runtime/coop_map_markers.c).
WORDS.update({0x7ac138: 0xd10203ff, 0x7a6e10: 0xa9bc7bfd, 0x7a56d0: 0xa9bd7bfd})
# The map screen's Fast Travel action and its call of the travel (runtime/coop_travel_request_ui.c).
WORDS.update({0x7bb5a4: 0xd10103ff, 0x7bb5c8: 0x97f69d78})
# The menus' two pad readers and the choice window's calls of them (runtime/coop_travel_request_ui.c).
WORDS.update({0x40b93c: 0xa9bd7bfd, 0x40ba84: 0xa9bd7bfd, 0x8cd248: 0x97ecfa0f, 0x8cd254: 0x97ecf9ba})
