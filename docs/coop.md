# Co-op: what m90403's split-screen mod does, and what to build on

Working notes for the `coop/pose-link` branch, step 0 of the roadmap in `HANDOFF-coop.md`: read m90403's
split-screen co-op mod (release 0.1.3-alpha, unpacked at
`L:\Emulation\Downloads\xcx-coop-split-screen-0.1.3\extracted\`) and decide whether to build on it. Read only;
nothing from it was built or run. Addresses are offsets into the 2.0.0 main (`main+0x...`).

## Recommendation

**Build on the mod. Don't write co-op from scratch.** It already does roadmap steps 2 to 4, and it does them the way
Seamless Co-op does: it runs XCX's own online-mission code (session, replicated player and enemy objects, battle
records, reliable channel) between two games and carries the game's own packets byte for byte. Two things in it are
missing for "two players on two PCs": a way to set up the internet link (it is written but never configured) and a
one-player-per-PC mode. Those are the contribution to aim for, after a port to current master.

The step-1 code on this branch (`runtime/platform/net.c`, `runtime/coop_wire.*`, `tests/coop_wire_*`) is not needed
for that path; it stays uncommitted until that is decided.

## How it works

### It reuses the game's own multiplayer code

- **The session.** The host calls the game's own host start, main+0x45cab0 (controller, 4, "XCX local", 0). The guest
  calls the game's join, main+0x45d180 (`coop_native_session_start.c`). Below that the mod puts in its own stand-ins:
  - a local backend in place of the Nintendo (NPLN) one, a 17-entry vtable (`coop_local_backend.c`). It drives the
    game's own listener callbacks: ready, peer, peer removed, closed, and data, which is the game's packet parser
    main+0xc078f0.
  - a local stand-in for the game's `__gs/m` messaging service (`coop_local_gsm.c`, `coop_local_subscription.c`).
  - a namespace config of its own, `xcx-local` (main+0x4df2a0), and a connection monitor that answers "connected"
    (main+0x3b5fbc).
- **Players.** Each game registers its player as the game's own online-player object (type 3, created by
  main+0x446720) and binds it to its actor. The game's own publisher sends the changes (HP, status rows, position and
  so on). On the other side, the game's event 0x4a brings the remote player into a party slot (main+0x462c30, party
  mode 0x20). The guest takes the fourth slot if it is free; otherwise an AI companion steps out for the session.
  The host also publishes its AI companions, which the game itself never does (a mission's party holds only humans).
- **Enemies.** The host owns them. Its placement spawns go down the game's own network-enemy path (type 4; the
  "network argument" of main+0x384c60), and enemies that existed before the session are promoted through main+0x443de8.
  Near the host the guest's own spawns are turned away, and its enemies are the game's own remote copies
  (main+0x124360); far from the host the guest keeps its own (see "The guest's own enemies"). There are 63 shared
  slots (slot 0 is the session's anchor), nearest first, because the game's remote-enemy list holds only 64. Identity is the game's 64-bit
  network id: the top 16 bits say whose object it is (1 host, 2 guest).
- **Combat.** At the point where the game would discard the battle-record pool, the mod calls the game's own publisher
  instead (main+0x4579b0 becomes main+0x457900). The guest's hits, the enemies' attacks and both players' arts then go
  through the game's own handlers.
- **Rewards.** Each game rewards the death of its own copy of an enemy, using the game's own test of whether the
  player took part. The experience and class-point routines quit inside an online session; the hook on the "in a
  session?" check, main+0x45e710, answers "no" for those callers only.
- **The world.** Each player fast travels alone (main+0x128bc0, see "Solo fast travel") or asks the party along (see
  "Request fast travel"); a game over on the host
  takes the guest with it. Time and weather come from the host. Each player keeps its own save, story and cutscenes; there
  is no cutscene sync.

### The link

- **What the release uses:** UDP on 127.0.0.1 (host on port 27880, guest on 27881), a 64-byte header, packets up to
  1400 bytes, a heartbeat every 100 ms (`coop_native_session_transport.c`). The game's own reliable layer handles
  ordering and resends. `play-coop.ps1` sets passthrough mode (the mod's checks only log) and a 30 fps cap.
- **Online mode, written but not wired up** (`coop_native_net.c`, `native_net = online`):
  - Encryption either way: DTLS 1.2 with EC J-PAKE through Mbed TLS, or a P-256 ECDH handshake with AES-256-GCM
    through Windows CNG. Both are keyed by a session password.
  - The peer is given as a plain IPv4 a.b.c.d:port; the host can send packets to it to open its own NAT.
  - Missing: the launcher never sets online mode or the key, there is no rendezvous, STUN or relay server (both
    sides need each other's public address, or a VPN such as Tailscale), there is no rejoin, IPv4 only, and the rest
    assumes split-screen (window placement, two pads on one PC).

### Weak points

- About 245 hook sites, each pinned to the 2.0.0 build and checked against its instruction words, and many fixed
  offsets into game structures. The game is not getting updates, so this is acceptable.
- Passthrough mode is labelled experimental: a malformed record goes straight to the game's handlers. The game's
  reliable stream has jammed at least once (a hit on a downed player, a comment in
  `coop_native_enemy_damage_runtime.c`).
- Known issues: lifts, scripted story enemies sometimes missing on the guest (its issue #1), the guest's row in
  Active Members, joining in combat. The story has been played to Chapter 1 only.
- The code carries many version tags (V63 to V465) and leftover observers: hard to read, and hard to send upstream as
  is.

## Porting it to current master

The mod is the 0.1.22 tree plus additions. Master is 401 commits past v0.1.22.

- **Small changes to shared files.** 8 changed files, about 300 lines in all: `recomp/gen.py` +69,
  `runtime/main.c` +51, `runtime/cfg.c` +41, `runtime/input.c` +33, `tools/build_game.py` +16, `runtime/boot.c` +13,
  `runtime/host.h` +11, `runtime/platform/win32.c` +6. The rest is new files: about 220 `coop_*` files (~40,000 lines)
  plus Mbed TLS. Master changed the same files since 0.1.22 (gen.py +174, input.c +243, cfg.c +82/-136,
  win32.c +125), so expect merge work in gen.py's hook emission and in cfg.c.
- **One new hook overlap.** The mod hooks the game's flag get and set (main+0xc96d0, main+0xc94a0), which master's
  `recomp/mod_state.py` hooks too since 0.1.22. Both can sit at the same entry, but the order matters. Its other
  overlaps (appendage, the mesh-guard patch at main+0xa31e54) already existed at 0.1.22 and the mod handles them.
- **Runtime internals it leans on:** `rt_call`, `rt_dispatch_lookup`, `kern_cpu`, saving and restoring `Cpu` with FPCR
  and MXCSR, `mem_kernel_alloc`. Check each still has the same meaning on master.

## Next steps

1. **Coordinate before coding.** m90403's issue #3 has WarpedEdge asking about this already. Tell them the plan (port
   to current master, then a one-player-per-PC online mode) and ask whether they would take it as PRs to their repo,
   or whether it is going upstream to jmars125/xcx-recomp.
2. **Port to master locally:** branch `coop/m90403-port` off `origin/master`, copy the mod's new files, redo the eight
   shared-file changes by hand on master, build without `--install` into a copy of the game folder. Credit m90403 in
   the commit and `THIRD_PARTY_NOTICES.md` (the mod is MIT).
3. **Two PCs over Tailscale:** works (the launcher's online mode below), with the DTLS link and rejoining; both
   games close a session the ordinary way, also during a battle, in a Skell, in an interior and right after a
   world change (see "Ending and joining again"). Next: a session that starts while a player is in an interior
   (today it waits until both are back in the overworld), and a way to meet without a VPN (rendezvous or relay).
4. **From playing online** (the first two-PC sessions, December 2026), in the order planned:
   - **Other players on the map.** Each human player shown on the minimap and the map screen with the game's own
     player arrow, turned with their facing and recolored per player. Done for both (see "The other players on
     the minimap" and "The other players on the map screen" below).
   - **Return to Skell for every player.** The main menu's Return to Skell (back to where the player left their
     Skell) was disabled during a session. Done for both (see "Return to Skell" below).
   - **Solo fast travel.** The host led every fast travel and the guest repeated it. Done: each player travels
     alone (see "Solo fast travel" below).
   - **Requesting a fast travel**, as in Elden Ring's Seamless Co-op: a player asks, the host agrees, and the party
     travels. Done (see "Request fast travel" below).
   - **Enemy render range.** Enemies seemed to appear late. It was the game's own rule, in solo play too: new enemies
     wait while others are still leaving. Done: the "Enemies appear while moving" setting (docs/world-detail.md).
   - **Enemies for each player.** Each human player gets their own enemies, so the players can split up across the
     map. Part 1 done: a guest far from the host has its own enemies, which the host neither sees nor fights (see
     "The guest's own enemies" below). Still to do: sharing them with the host, and meeting up while both players
     have enemies around them.
   - **NVIDIA features** such as ray-traced global illumination: a renderer feature for master, not co-op.

## Playing online

`tools/coop/play_coop.ps1 -Online host|guest` starts only this computer's game. Each player needs the co-op build
(`python tools/dev_build.py --game <game folder> --coop`), a save and one controller. A player who installed with
XCX-Setup needs neither git nor the toolchain: unpack the branch's Download ZIP from GitHub and, inside it, run
`<XCX-Setup>\python\python.exe tools\dev_build.py --setup <XCX-Setup> --game <game folder> --coop`. Or double-click
`Play Co-op Online.cmd` there (`tools/coop/play_online.ps1`): it finds the game folder XCX-Setup installed last and the
XCX-Setup folder (or asks for each with a folder window), builds, asks host or join, and starts the launcher. Checked with XCX-Setup 0.1.23 and no git: the first build took 4 minutes. Both use the same password; the
launcher turns it into the link's key and the session number (PBKDF2-SHA256), passes the key to the game in its
environment only, and never writes it to a file.

On the host's computer:

    powershell -ExecutionPolicy Bypass -File tools\coop\play_coop.ps1 -Game "<game folder>" -Online host

On the guest's computer:

    powershell -ExecutionPolicy Bypass -File tools\coop\play_coop.ps1 -Game "<game folder>" -Online guest

The guest types the host's address into Play in Private Squad (below). `-Peer <address>` still gives it in advance,
as the host's Tailscale address or MagicDNS name; then what is typed in the game is used only when it is an address.

- The host listens on UDP 27880 (`-Port` changes it on both sides; the guest writes it as `-Peer <address>:<port>`).
  Windows asks the first time whether `xcx.exe` may accept connections. Over Tailscale nothing needs forwarding.
- The game's own Online menu begins and ends the session; online play opens no small window. Each player loads a
  save and, in the world, opens Online > Connect to Server (the game also opens that Squad Select screen by itself
  right after a load). The host picks Create Private Squad; its passcode field says "copied" and the clipboard holds
  the host's address, Tailscale's or a LAN address with hyphens for dots (`100-64-0-1`, the port after another hyphen
  when it is not 27880), which the launcher also prints. The guest picks Play in Private Squad and types or pastes
  that address. The password still comes from the launcher. Each then sees the game's details screen, whose
  status reads waiting (the host), linked, then 2 / 2 once both players are in the session; Start Game returns to
  the world. While joined, Connect to Server is greyed out (the game counts the player as connected) and Change Squad
  opens Squad Select; Play in Private Squad there shows the in-squad screen, whose Leave Squad ends the session. See
  "The Online menu" below.
- The link is DTLS 1.2 with EC J-PAKE through Mbed TLS (`deps/mbedtls`, `native_net_link = dtls`): a password-
  authenticated exchange, so neither a recorded handshake nor someone answering in the host's place can test password
  guesses offline. `-Link cng` selects the mod's first link (P-256 ECDH and AES-256-GCM through Windows CNG) for a
  build without Mbed TLS, where whoever answers the guest's call can test guesses offline. Both computers must use
  the same link.
- Ending and joining again. Leave Squad ends the session on both games; each rebuilds its own party and world
  and plays on single-player. Choosing the card again starts another session in the same two games (the host
  listens, the guest calls; `coop_native_session.c` after_session puts the co-op modules back as they were before the
  first session, `runtime/session_state.c`). When the other game closes or the connection is gone for 30 seconds the
  session ends the same way, and the game is ready for the next one at once: a guest that restarts its game joins the
  host that kept running.
- At the close the host gives every shared enemy back to the game with the game's own retirement of an actor and its
  children (main+0x1ef7e0; `coop_native_enemies.c` close_natural). The enemies vanish for the 3 s until the world
  rebuild places them again. The guest gives its copies back the same way (`coop_native_enemy_receive.c` close_copy). The
  one reference each of its slots holds is released once the object is unregistered: the guest's copies still are
  registered when their actors are gone, so the slot reports quiet after 2 s and the reference is released after
  the original's teardown, before the modules' state is put back (xcx_native_enemy_receive_release_kept).
- The guest's original session has to stay up until the guest's modules are quiet. The original probes a silent
  peer after 0.5 s (main+0xbea4a0 calls main+0xbeb480) and marks the peer failed when that send is refused; on
  the guest that ends its session at once. So a closing guest takes the original's packets and drops them
  (`coop_native_session.c` send_packet) instead of refusing them.
- A close that is not quiet after 15 s is forced (`coop_native_session.c` rt_coop_native_session_tick,
  `CLOSE_WATCHDOG_MS`): the original session is closed without the modules, what they still hold stays allocated
  until the process ends, and the party and world rebuild and the next session follow as usual. It is a safety
  net: no tested state needs it (the test aid's `stuck` line below forces it).
- A close after a world change is an ordinary close. When the world has changed under the player modules (a fast
  travel just before or during the close, or a link that was silent while the other game travelled) they stop for
  the session ("quarantined: world/session owner changed", "the world changed before the close"). What they
  held belonged to the world that is gone: the actors and the party slot went with it, the original session's
  own close takes the two player objects, and the two references the module holds stay allocated. So a
  stopped module reports quiet to a close (`coop_native_players.c` xcx_native_players_controller,
  `coop_native_player_flow.c` xcx_native_player_flow_tick, the faulted slot in `coop_native_enemies.c`) and the
  session ends at once instead of after the 15 s. A world change still loading when the session has ended is
  waited for before the rebuild (after_session, stage 0).
- Interiors. A session closes the ordinary way with either player in an interior (End and a lost connection,
  tested in the BLADE Barracks). There the party is not rebuilt in place ("no in-place travel"): the game
  rebuilds it at the next world change, when the player leaves. A new session starts only once both players
  are back in the overworld, as the first one does.
- The guest's own enemies. Outside a session the guest places its enemies as single-player does; inside one its
  placements are turned away and the host's copies take their place, as the mod intends
  (`coop_native_enemies.c` natural_spawn, xcx_native_enemies_guest_joined, set by `coop_native_session.c`
  rt_coop_native_session_tick from the announced session until its transport closes). No enemy is there twice:
  every join, the first one and each later one, begins with the guest's coordinate travel to the host
  (`coop_native_fast_travel.c` xcx_native_fast_travel_join), which makes the game remove the guest's own enemies
  and ask for the area's placements again, and those requests are the ones turned away (58 at FN Site 116 at
  each join). Before, the guest's world stayed empty between sessions.
- On foot or riding across a rebuild. The coordinate travel's request byte +0x33 puts the player into its Skell
  on arrival (main+0x130864 sets it; the fast travel main+0x128bc0 leaves it 0). It is now set only when the
  player rides at that moment, or at a join to a host that rides (`coop_native_fast_travel.c` travel_byte33).
  Before, every rebuild after a session and every join put both players into their Skells.
- The join's coordinate travel waits while the guest's map screen is open, and the guest's game gets no input from
  0.3 seconds before it until the travel is done (`coop_native_fast_travel.c` xcx_native_fast_travel_join and
  join_check). When the guest opened its map just as the travel began, the game built the world at the host
  but left the guest's player where its save had put it. The world kept its "travel pending" bit
  (*(main+0x1df5960)+0x10, bit 0x4), so main+0xf0b44 refused every fast travel after that. The log says how each
  join's travel ended ("native join: the join's travel is done ...").
- A copy that dies in the ordinary way on the guest gives its reference back like a closed one
  (`coop_native_enemy_receive.c` owner_release): at once when its object is unregistered, else after the
  session. Before, each death kept one reference until the process ended.
- The host's table of local placements (`coop_native_enemies.c` locals) is carried across the state restore
  (xcx_native_enemies_placements_take and _put). Before, the enemies the rebuild had placed up to the restore
  were forgotten and the next session shared fewer (46 of 58 when the restore came at once, none when the host
  had waited for Connect Again). How many enemies a session shares also follows the time of day: FN Site 116 has
  58 placements by day and 43 at night.
- Checked on one PC (host and guest over 127.0.0.1), then between two PCs on one tailnet: the link connected, both
  games completed the two-player join, and in about 17,000 datagrams at a 35 ms round trip nothing was lost or forged.
  DTLS and rejoining were checked on one PC: three sessions in a row in the same two games (End, then Connect Again,
  twice), and a guest that closed its game and started again joining the host that kept running. Then the build of
  this branch with the DTLS link was played between the two PCs over Tailscale (guest on the second PC, host by its
  MagicDNS name): the session joined and play went on without a fault.
  Closing was checked on one PC with End from either side and with a lost connection (one game's process frozen
  for 36 s): with the host in a battle, with the guest in a battle with a shared copy, with both players in
  their Skells, with the host or the guest in an interior, and right after or during a travel of either player.
  Every close finished the ordinary way on both games and the next session joined.
  Open: once, about a second after its state had been put back following a lost connection, the guest crashed in
  the original's main+0x924c80. That function walks a list of timed nodes in the manager at [main+0x1dc1410]
  (a table of 0x128-byte entries with a delayed-release list behind it) and read a node pointer that was not a
  pointer any more: heap memory that had been reused. That build gave a slot's reference back while its object
  was still registered with the session's property manager, so the original could write into memory already
  freed. The reference is now given back only once the object is unregistered, or after the original's
  teardown, and seven more lost-connection closes of the guest ended without it. The link between
  the two is an inference, not a proof: the crash was seen once and never reproduced on purpose.
- Test runs: `-TestEnv <file>` gives the games extra `XCX_*` settings (one `NAME=value` per line), for example
  `XCX_INPUT_LIVE_SCRIPT` (button presses from a file) and `XCX_TEST_TRAVEL_FILE` (`coop_native_fast_travel.c`
  xcx_native_test_travel_tick). Lines of that file, each with a growing serial: `<n> <x> <y> <z>` a coordinate
  travel, `<n> skell <x> <y> <z>` the same into the Skell, `<n> jump <id>` the game's fast travel to a skip-travel
  id (1 is the BLADE Barracks, 3 the Central Industrial District), `<n> stuck` holds the next close so that the
  15 s watchdog ends it.

### The Online menu

Co-op registers as the Online add-on of WarpedEdge's squad screen hooks (`runtime/coop_squad_screen.c`,
[docs/sim-online/coop.md](sim-online/coop.md), "The registration call") when the game plays online co-op
(`native_net = online`), and the launcher sets `online_mode = coop`, which routes Create Private Squad and Play in
Private Squad to it. What each part does:

- Create Private Squad (the host) and Play in Private Squad (the guest) give the opening permission that the launcher's
  connect file gave before (`coop_native_session.c` xcx_opening_offline_tick), and allow a new session after a Leave.
  The wrong card for the role answers with the game's failure window and our words.
- The host's details screen opens at once, with the address the launcher found (`native_net_address`) as its
  passcode. The game's passcode field holds six characters, so it copies a longer passcode to the clipboard and the
  field shows "copied".
- The guest's join takes the typed address (four numbers and an optional port, joined by hyphens) and the session
  thread gives it to the link before the link connects (`coop_native_session.c`, `xcx_coop_squad_peer`); each new
  session gets it again, since the link's settings are put back with the modules' state. Text that is no address is
  refused, unless the launcher gave `-Peer`, which then stays. The join is answered at once and its details screen shows the link's
  status (calling, refused when the host refuses the password, linked, 2 / 2). It does not wait for the link: a save
  in Online mode opens Squad Select before its world loads, and the link starts only once the player stands in the
  world, so a join that waited for it was never answered (the game's "cannot be found" after 20 s).
- Leave Squad ends the session the ordinary way (`close_request`) and no new session starts until a card is chosen
  again (`online_disconnected`), as after the launcher's old End button. The other game sees the peer close and
  listens or calls again by itself.
- After a session ends, the world rebuild waits for the player to stand in the world, not in a menu. A card chosen
  before the rebuild has finished is answered at once with "The last session is still ending", instead of a join
  that waits 20 s for nothing.
- While both players are in the session, `online_ext_session(1)` tells the Online routing so, which enables Change
  Squad, Player List and Rankings (WarpedEdge's answer table rows) and makes Play in Private Squad open the in-squad
  screen.

The state lives in `coop_squad_screen.c` and not in a `coop_native_*.c` file, because those files' static variables
are put back after every session (`runtime/session_state.c`) and the player's choice has to outlive the session it
ended. Tested on one computer: start from the cards, Leave Squad from the guest, join again (over 127.0.0.1); and the
guest given no address, pasting the one the host's screen copied (the computer's own Tailscale address). Both games
reached 2 players each time. Not yet tried: Player List and Rankings while joined, the host leaving, a wrong address,
two computers.

### The other players on the minimap

The minimap gives every party member but the leader a small dot, and the other player holds one of those party slots
in each game. `runtime/coop_map_markers.c` (xcx_coop_map_markers_minimap, hooked at main+0x883220, right after the
minimap's party updater main+0x87fe00) turns that one dot into the game's own player arrow:

- the picture: pattern 0 (the player arrow) of the icon's `rect_IconQuest` pane, where the game sets pattern 3 (the
  party dot);
- the angle: the party entry's facing (+0xd70), the value the leader's own arrow reads;
- the color: a multiply and an additive color per party slot (orange, green, magenta), written every frame because
  the updater rewrites the icon's color each frame.

The icon is found by the party entry's id and its position, which the updater has just copied into the icon's record.
Nothing is drawn by the host: it is the game's own widget. Not handled yet: the rotating minimap (the camera angle is
not taken off the other player's facing).

### The other players on the map screen

The map screen (Y in the field: the Map, Segments and FrontierNav tabs) draws the player's arrow and no party member.
Its view keeps the player's marker in one fixed slot (view+0x770, built by main+0x7abec0) and has no list of such
markers, so `runtime/coop_map_markers.c` (xcx_coop_map_markers_map) keeps one more marker of the same kind for the
other player: the same layout copy (main+0x919480) and icon class (main+0x6739f4, `mc_IconMap`), made with the game's
own calls and held in host memory. Three hook sites:

- main+0x7ac138, the view's per-frame update of the player's marker: makes the marker once the player's own stands,
  then each frame asks the map's scroll layer where the other player's world position (party entry +0xd50) is on
  screen under the present pan and zoom (main+0x556490), moves the icon there, turns it and colors it;
- main+0x7a6e10 (the view clears its markers) and main+0x7a56d0 (the view's dtor): release the layout copy before
  the game lets go of its parent. These two run in every state of the session.

The marker stands only while both games are in the same area and the other player is on the shown continent:

- each game sends the other its map name (the game state block main+0x1f97d90 +0x148) with every heartbeat, as a
  small state message of the session link (kind 12, `coop_native_session_transport.c`, sent from
  `coop_native_world_follow.c`). Every continent of Mira is the one map "ma9990", so this tells an interior or
  another scene apart, not another continent. An older build ends the link on that message kind, so both players
  need a build that has it;
- Mira has one set of coordinates, so a player on another continent lands outside the shown continent's map picture;
  the marker stands only on the picture, with a tenth of its size to spare (the game's own sum for the player runs a
  little past the edge).

The marker's arrow (`rect_IconMapOn`) and its cone (`rect_Img01`, the camera's direction on the player's own marker)
both show the other player's facing: their camera is not known here. The colors are the minimap's. The marker is not
entered in the list the map cursor snaps to, so the cursor passes over it. Tested with two games on one computer,
both ways: the marker stands at the other player's place on the Map and Segments tabs, follows pan and zoom, moves
and turns while the map is open, and is released and made again over two closes and reopens. Not yet tried: the other
player on another continent (the checks are tested only with both on the same one) or in an interior, three or four players (one marker only today), the other player
leaving while the map is open.

### Taking members out of the party

The host's AI members are copied in the guest's game (see "Players" above). When the host took a member out in
Active Members, the slot's object was no longer updated and nothing told the guest. The copy stood still and stayed
for the rest of the session. Members put back later were matched against those frozen copies (friend's report,
2026-12-21).

The game's own word for "this actor is gone" is the object's state 2 (`runtime/coop_native_presence.h`). The guest
already uses it for the player and the Skells.
- **Host** (`runtime/coop_native_companions.c`, host_member_gone and host_member_back): a slot with no member (record
  mode 0, no actor) gets state 2 through the game's setter main+0x447610, and the object's update keeps running so that
  the state is sent. The slot's Skell object gets state 2 the same way. When a member is put in the slot, the object
  takes the new character's block, then its earlier state.
- **Guest** (guest_gone): the game does not remove the copy by itself. If the copy still stands a second after state
  2 arrives, the guest asks for the game's event 0x4a with selector 2 once, which removes it. When the state comes
  back, the game builds the copy by itself; the guest asks for the creation only if nothing stands 1.5 s later.

Tested with two games on one computer:
- The host took Mia out of the last slot (the guest's copy and her Skell went away), then put Elma in the empty slot
  (the guest got Elma and her Skell).
- The host took Lin out of the middle slot. The game leaves the gap; it does not move Mia up. The guest removed Lin's
  copy, and Mia's stayed. Lin put back in the same slot was built again on the guest (by the creation asked after
  1.5 s).

A Skell's HP is worked out when it is built, from its pilot, and does not change after. The guest builds a received
Skell only once its slot's character exists (`runtime/coop_native_skell.c`, remote_update). At session start and
after a world reset that was already the order. When a member is put back, the two objects come back in the same update
and the Skell was built first: Lin's Ares 90 (Lv. 80) showed 41,000 HP on the guest, 57,400 on the host. With the
wait both show 57,400. A read-only log line, "Skell HP slot", reports each party Skell's HP on both games when it
changes (`runtime/coop_native_companions.c`, skell_hp_watch).

### Changing gear

The other game builds each player's character, and the host's AI members, from a character block held in their
network object (property key 6, object +0x218 to +0x564; version byte at +0x560). A gear change during a session did
not reach the other game (friend's report, 2026-12-21), for three reasons:
- **Stale refresh.** When a menu that changed gear closes, the game sends the player's block itself (main+0x4def50 to
  main+0x462c80 to the setter main+0x449710). But the avatar's data doesn't hold the new gear yet, so the block it
  sends holds the old gear. On the guest the refresh finds no object at all.
- **Rebuilt character mistaken for a world reset.** The same menu close builds the player's own character again: party
  slot 0 gets a new actor and handle, and nothing else in the world changes. The player layer took the new handle for a
  world reset and reserved the other player's slot again. Its guard found the other player's living character there and
  waited forever. Meanwhile every outbound carrier with a property record was held ("world rebind pending"), so nothing
  left the game until the end of the session.
- **AI members compared by name only.** The host compared only the first 0x40 bytes of each member's block, the name.

What runs now:
- **Gear check** (`runtime/coop_native_players.c`, gear_refresh and gear_send). About once a second, on both games, the
  player's block is built as the game would build it now (main+0xd5dc, then main+0x34a700). When it differs from the
  previous one at two checks in a row, it goes to the setter with this game's own object. After the game's own refresh,
  the gear part already in the object (+0x290, 0x279 bytes) is compared first. If it matches, nothing more is sent.
  - The other game raises the appearance revision in the read that brings the new version. It posts the rebuild only at
    its next read of the object, and a player standing still publishes nothing more. So the state block is marked changed
    30 and 120 publications after a send, which gives the other game that read.
- **Rebuilt character** (`runtime/coop_native_player_flow.c`, master_replaced). A new handle in slot 0 is not a world
  reset when the other player's character is still the one the flow built, in its slot and held by the received object,
  and the area is unchanged. The new handle is taken over and nothing is reserved again.
- **AI members** (`runtime/coop_native_companions.c`). The host compares each member's whole block, so a member's gear
  change is sent like a member change. The member's state block is marked changed 30 and 120 updates after a new
  block (object_update), for the same owed read as the player's.

A read-only log line reports the received block's checksum, version and revision on each game ("character block
checksum", `runtime/coop_native_player_flow.c`).

Tested with two games on one computer:
- The host changed its melee weapon. The guest loaded the host's new weapon models (the same files the host loaded)
  and rebuilt the host's character, block version 2.
- The guest changed its melee weapon. The host loaded the new models and rebuilt the guest's character.
- In both directions the shared enemies stayed.
- The host gave Lin Ultra Ceramic Haven II in place of Advanced Titanium Shield. The guest built her again with the new
  shield's model, at the read the follow-up mark brought. Without that mark the rebuild never came.

Not done:
- The other game builds the character twice per change, first from the stale block and then from the right one, a
  few seconds apart.
- The enemy, Skell and player layers still take the menu close for a world reset. The guest's shared-enemy copies are
  removed and built again, as after a fast travel. One "character rebuilt in place" signal from the player layer would
  spare that.

### Return to Skell

The main menu's Party > Return to Skell takes the player back to the Skell they left in the field. During a session it
was greyed out on both games ("You cannot use this now."). The row's handler (main+0x837aa8, op 1) requires a byte that
main+0x4162a8 stores each frame (field+0x210d1) from main+0xf16b0. That check starts with the fast-travel "not now" list
main+0xf0b44, and one of its terms refuses while an original online session is up (main+0x45e710; see "Coordinated fast
travel" in `runtime/coop_native_fast_travel.h`). The action asks main+0xf16b0 again (main+0x41de78) before
main+0x130864 moves the player.

`runtime/coop_native_fast_travel.c` (xcx_native_fast_travel_bypass) answers that one term "no session" when main+0xf0b44
was called from main+0xf16b0 (return address main+0xf16c0), on the host and the guest: each player's Skell is their
own. Every other condition stays the game's, so the row is still greyed with the game's own reason, for example
"This cannot be used while piloting a Skell." (seen in the test). Tested with two games on one computer: on foot, away from the Skell, the row is
chosen on each game in turn; the player fades out and back in their own Skell at its place, the game auto-saves as in
solo play, and the other game keeps the link. The guest's world rebuild is its own, and world follow leaves it alone.

### Solo fast travel

Each player's fast travel moves that player only. The map's Fast Travel was refused on the guest ("not available")
for the same reason Return to Skell was: the game's "not now" list main+0xf0b44 refuses while an original online
session is up. `runtime/coop_native_fast_travel.c` (xcx_native_fast_travel_bypass) now answers that one term "no
session" on both games for the fast-travel check (main+0x562be0, return address main+0x562cb8), the per-frame
fast-travel state (main+0x4162a8, return address main+0x4162dc) and Return to Skell (return address main+0xf16c0).
The host sends a fast travel for the guest to repeat only when it is a party travel ("Request fast travel" below);
any other xcx_native_fast_travel_warp_observe only logs.

Tested with two games on one computer: the guest fast travelled from FN Site 116 to FN Site 102 from its map while
the host stayed at FN Site 116 without a load; then the host travelled to FN Site 102, the guest's game did not
rebuild its world, and the host's Skell and enemies appeared next to the guest. Both games kept the link. While the
guest stood alone at FN Site 102 its minimap showed no enemies: the host owns every enemy and shares those near
itself. That is fixed: see "The guest's own enemies" below. Not yet tried: a travel into an interior (see "Interiors" below), and a
travel during a battle the other player is in.

### The guest's own enemies

The host owns the enemies of the session and shares those nearest itself. The guest used to turn its own placements
away, so a guest that went off alone found an empty world. Now the guest's game keeps a placement it makes more than
400 m (in the ground plane) from the host as an ordinary enemy of its own, as in single-player play
(runtime/coop_native_guest_enemies.c, called from coop_native_enemies.c xcx_native_enemies_natural_spawn). The host's
spawners place enemies up to about 400 m out, so nearer placements are still turned away and the host's copies are
the only enemies around the host.

- The host does not see the guest's own enemies, and a fight with one is the guest's alone. Sharing them is the next
  part of "Enemies for each player".
- When the host comes within 350 m of one of the guest's own enemies, the guest retires it with the game's own
  request (main+0x1ef7e0, as the host retires far shared enemies), once it is idle: full HP and no battle with
  anyone. A fight already running ends first. Its spawner asks again later, and that placement, now near the host,
  is turned away, so the host's copy of it is the only one. The 50 m between the two distances keeps an enemy at the
  edge from being placed and retired over and over.
- Where the host is: its Skell while it rides (coop_native_skell.c xcx_native_skell_teammate_place), else its
  character, else the place the guest's party list keeps for it, the one its minimap arrow follows
  (coop_native_player_flow.c xcx_native_player_flow_teammate_place). While none is known, placements are turned
  away and nothing is retired, as before.
- `native_guest_enemies = off` in the guest's xcx.ini (`XCX_NATIVE_GUEST_ENEMIES`) turns this off: the guest turns
  every placement away. `share` (in both games) also shares them with the host: see below.

Tested with two games on one computer, the host riding its Skell at FN Site 116:

- The guest fast travelled alone to FN Site 102, about 3.6 km away. It placed 36 enemies of its own and its minimap
  showed them, where before it showed none.
- The host then travelled to FN Site 102. The guest retired 34 of its own enemies within about 10 s and received 36
  of the host's shared copies, 20 of them within 150 m.
- The guest travelled back to FN Site 116 alone and placed its own enemies there again.

No crash or fault in either game. Not yet tried: a fight with one of the guest's own enemies, and a guest walking (not
travelling) towards the host.

Sharing them with the host, first step. The spawn (main+0x384c60) makes a network enemy only on the game that created
the session: inside a session it tests the session controller's byte +0x10e8 (the controller main+0x46014c returns;
the session's creation sets the byte at main+0x45cb84) and returns no enemy when it is 0, as on the guest. The test aid
`XCX_TEST_GUEST_SHARE=1` (both games) sends the guest's first three far placements down that path with the byte set for
the one call; a hook where the call returns (main+0x384bac, coop_native_enemy_spawn_observe.c
xcx_native_enemy_spawn_returned) puts it back. In a pair run the guest's game made three network enemies with ids in
its own namespace (2), owner peer 2, and sent them itself; the host's game read all three (its type-4 post-read). Both
games kept running and refused no more carriers than without the aid.

Second step, the host's copies: `native_guest_enemies = share` in both games' xcx.ini. Slots 48 to 63 of the 63
become the guest's (coop_native_enemy_spec.h XCX_NATIVE_GUEST_SLOT_FIRST): the host's own enemies use 1 to 47, and
the host runs the copy code (coop_native_enemy_receive.c) on 48 to 63 for the guest's enemies, as the guest runs it
on 1 to 47 for the host's. The guest sends up to 16 far placements down the network path, and each frame runs each
one's own update (main+0x43af2c, as coop_native_enemies.c publish does for the host's), which hands its HP, state and
owner key (2) to the game's property manager. Without that the host got the appearance and never the values, and
made no actor. In a pair run the host made actors for 4 of the guest's enemies, with the guest's HP. Not yet seen on
the host's screen: they stood 450 to 550 m from where the host arrived. The test aid `XCX_TEST_GUEST_NEAR_M`
(guest) retires the guest's own enemies only that near the host, for a close look.

After a travel of its own a game used to copy none of the other player's enemies for the rest of the session: while
it loads, its party leader's handle stops resolving, and the copy code's world check quarantined every slot ("enemy
guest master generation"). Now a slot whose session is unchanged waits for the new world and starts over, keeping the
other player's enemy ids, so their copies are made again (coop_native_enemy_receive.c own_travel). In a pair run with
both games travelling, no slot was quarantined, and the host made 9 copies of the guest's enemies after its own
travel.

The test file (`XCX_TEST_TRAVEL_FILE`) is now read from its end when a game starts: lines left from an earlier run
are skipped, where before a new game acted on the newest one (both games fast travelled at boot).

### Request fast travel

A player who picks Fast Travel on the map is asked first, in the game's own choice window: "Fast travel alone, or
ask the party to come along?" with Travel alone, Ask the party and Cancel (B cancels too).

- **Travel alone** is the solo fast travel above.
- **Ask the party** on the host travels at once, and the guest repeats the travel.
- **Ask the party** on the guest sends a request and shows the toast "Fast travel request sent to the host." The
  host's game shows the game's own Yes/No window, "<guest's name> asks to fast travel the party to <place>. Travel
  together?", with the place named as the map names it ("FN Site 103", "Barracks Interior"). Yes makes the host's
  fast travel to that place, and the guest repeats it; a guest still on its map travels through the map's own Fast
  Travel, so its map closes as usual. Otherwise no one travels and the guest gets a notice:
  - No or B: "The host declined the fast travel."
  - No answer within 20 seconds: "The host didn't answer the fast travel request."
  - Yes while the game refuses fast travel (the host in a battle, or on a screen such as Battle Spoils): "The host
    can't fast travel right now."; the host gets "Fast travel is not available right now."
  A guest that hears nothing in 25 seconds withdraws the request ("No answer from the host.").
- While a window is up the game under it gets no input (`runtime/input.c` input_lease), so the stick moves only the
  window's cursor, not the map or the player's character.

The pieces:

- `runtime/coop_travel_request_ui.c` is the game's UI. The choice window is the game's own (main+0x929fdc opens it,
  main+0x92a0d4 reads the answer, main+0x92a0a4 closes it) with our text in plain strings. The toast is the game's
  red field toast (main+0x928f20 with message 0x241), whose row in the message table holds our text for a few
  seconds (`runtime/native_ui_adapter.c` rt_native_ui_toast_show). The map's Fast Travel action, main+0x7bb5a4, is
  hooked: when the travel is available it is held behind the choice window, and the window's answer runs it, drops
  it or reports it as a party travel. The window's two pad reads, main+0x40b93c and main+0x40ba84 at their call sites in
  main+0x8cd234, are answered from the pad. Without a running session the hook passes through, so offline play is
  unchanged.
- `runtime/coop_travel_request.c` is the request and its answer. Each game repeats its latest trip state with every
  heartbeat in a new session message, TRIP (kind 13, 40 bytes: kind, answer, request number, destination, and the
  asking player's name). **A build with a different TRIP ends the link on this message**, so both players need the
  same build.
- The place's name: the FLD_Location row whose SkipTravel_id is the destination, its Loc_name, read through the
  game's own table reader as the map's place window does (`runtime/coop_travel_request_ui.c`
  xcx_coop_travel_ui_place_name). The player's name is the game data's avatar name.
- `runtime/coop_native_fast_travel.c`: xcx_native_fast_travel_party_next marks the host's next original fast travel
  as a party travel, which the world message carries to the guest as before solo fast travel.

Tested with two games on one computer:

- The host chose Ask the party at FN Site 116 and both games arrived at FN Site 102.
- The guest asked for FN Site 102 and FN Site 103. With Yes both games travelled together and the guest's map
  closed by itself. With No and with no answer nobody moved and the guest got the notice.
- The host's question named the guest and "FN Site 102", "FN Site 103" and "Barracks Interior".
- With the host's main menu open, Yes closed the menu and both games travelled.
- During a battle, and on Battle Spoils, Yes was refused by the game: nobody moved, and both players got a notice.
- Into an interior: both games arrived in Barracks Interior.
- Travel alone still travels one player.
- The test aid (`XCX_TEST_TRAVEL_FILE`, `runtime/coop_travel_request_ui.c` test_tick) can pick Ask the party for any
  destination ("party <id>") and list every place with its name ("places").

### Between two homes

The first test between two households (2026-12-13, about three hours): the host's PC shared with the guest's
tailnet through Tailscale device sharing, the guest built with `Play Co-op Online.cmd` from the branch's Download
ZIP, keyboard and mouse on the guest. The connection went through a Tailscale relay (DERP) at a 40 to 60 ms round
trip, with short "contact interrupted" and "restored" gaps that recovered by themselves.

- A shared device is not reachable by default. The host's tailnet policy has to let the sharee in, for example a
  grant from `autogroup:shared` to the host's address on UDP 27880; without it the guest's window shows "Link: no
  answer". `Send Co-op Logs.cmd` (`tools/coop/send_logs.ps1`) packs the newest logs and crash report into a zip on
  the Desktop for a player to send.
- Worked: the join, shared enemies and battles, riding Skells side by side at speed, End and Connect Again.
- Opening the map or a menu stalled the guest's game for 3.5 to 4 s, and once for 50 s, long enough for the host
  to end the session (30 s without contact). The co-op build's layout-pane trace (`XCX_BUILD_OPENING_TRACE`,
  `coop_native_enemy_spawn_observe.c`) wrote a line for every pane resource and every wrapper release, two thirds
  of a 360,000-line log, on a disk that was slow to take them. Both lines now write the first 64 and then a count
  (opening_resource, and the wrapper release in the same file).
- Interiors. As above, a session is for two players in the overworld: one player in an interior desynchronizes the
  two games until both are outside again.
- The guest's enemies stopped for good after a while, most surely after following the host's fast travel: once
  the host removed an enemy before the guest's copy of it was ready, that slot waited for "ready" forever, the
  original had already taken the actor off its remote-enemy list, and the count check before every creation
  (`coop_native_enemy_receive.c` creation_capacity) refused every later copy until End and Connect Again. A copy
  that is not ready now ends with the host's removal like a ready one (remote_dead). Checked on one PC: after a
  follow, 38 copies were created and all 38 became ready.
- The host's Skell was gone for the guest after it had been destroyed and repaired in the Barracks: the host's
  Skell object kept carrying the destroyed Skell's record, because the receiver's comparison of two records does
  not look at the wreck state (+0x3f9), and the original builds no Skell from a record that has it set. A change of
  the wreck state now stores the record too (`coop_native_skell.c` record_refresh). Not yet checked in a run.
- The host crashed once, and another time two AI followers' animation arrays were overwritten, after the host's
  world had stood paused (menu or map) for 13 s to 2 minutes while the session went on. An action object's request
  list has 100 entries, its push (main+0x248b30) has no bounds check, and a paused world does not drain it; the
  101st request wrote past the object into the array behind it. The push now leaves out a request that finds the
  list full (`coop_native_companions.c` xcx_native_companions_request_guard) and logs who posts it.
