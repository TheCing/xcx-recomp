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
  The guest's own spawns are turned away, and its enemies are the game's own remote copies (main+0x124360). There are
  48 shared slots, nearest first, because the game's remote-enemy list holds only 64. Identity is the game's 64-bit
  network id: the top 16 bits say whose object it is (1 host, 2 guest).
- **Combat.** At the point where the game would discard the battle-record pool, the mod calls the game's own publisher
  instead (main+0x4579b0 becomes main+0x457900). The guest's hits, the enemies' attacks and both players' arts then go
  through the game's own handlers.
- **Rewards.** Each game rewards the death of its own copy of an enemy, using the game's own test of whether the
  player took part. The experience and class-point routines quit inside an online session; the hook on the "in a
  session?" check, main+0x45e710, answers "no" for those callers only.
- **The world.** The host leads fast travel (main+0x128bc0) and the guest repeats it; a game over on the host takes
  the guest with it. Time and weather come from the host. Each player keeps its own save, story and cutscenes; there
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
3. **Two PCs over Tailscale:** works (the launcher's online mode below), with the DTLS link and rejoining. Next: an
   orderly close on the guest (it ends through the "kept until the process ends" fallback and keeps a few retained
   references per session), closing during a battle, in a Skell or in an interior, and a way to meet without a VPN
   (rendezvous or relay).

## Playing online

`tools/coop/play_coop.ps1 -Online host|guest` starts only this computer's game. Each player needs the co-op build
(`python tools/dev_build.py --game <game folder> --coop`), a save and one controller. Both use the same password; the
launcher turns it into the link's key and the session number (PBKDF2-SHA256), passes the key to the game in its
environment only, and never writes it to a file.

On the host's computer:

    powershell -ExecutionPolicy Bypass -File tools\coop\play_coop.ps1 -Game "<game folder>" -Online host

On the guest's computer, with the host's Tailscale address (`tailscale ip -4` on the host) or its MagicDNS name:

    powershell -ExecutionPolicy Bypass -File tools\coop\play_coop.ps1 -Game "<game folder>" -Online guest -Peer <address>

- The host listens on UDP 27880 (`-Port` changes it on both sides; the guest writes it as `-Peer <address>:<port>`).
  Windows asks the first time whether `xcx.exe` may accept connections. Over Tailscale nothing needs forwarding.
- Each player loads a save and presses Begin Online Co-op once in the world. The small window then shows the link's
  state, and End Online Co-op ends the session (each game goes on single-player).
- The link is DTLS 1.2 with EC J-PAKE through Mbed TLS (`deps/mbedtls`, `native_net_link = dtls`): a password-
  authenticated exchange, so neither a recorded handshake nor someone answering in the host's place can test password
  guesses offline. `-Link cng` selects the mod's first link (P-256 ECDH and AES-256-GCM through Windows CNG) for a
  build without Mbed TLS, where whoever answers the guest's call can test guesses offline. Both computers must use
  the same link.
- Ending and joining again. End Online Co-op ends the session on both games; each rebuilds its own party and world
  and plays on single-player. Connect Again in the same window starts another session in the same two games (the host
  listens, the guest calls; `coop_native_session.c` after_session puts the co-op modules back as they were before the
  first session, `runtime/session_state.c`). When the other game closes or the connection is gone for 30 seconds the
  session ends the same way, and the game is ready for the next one at once: a guest that restarts its game joins the
  host that kept running.
- At the close the host gives every shared enemy back to the game with the game's own retirement of an actor and its
  children (main+0x1ef7e0; `coop_native_enemies.c` close_natural). The enemies vanish for the 3 s until the world
  rebuild places them again.
- Checked on one PC (host and guest over 127.0.0.1), then between two PCs on one tailnet: the link connected, both
  games completed the two-player join, and in about 17,000 datagrams at a 35 ms round trip nothing was lost or forged.
  DTLS and rejoining were checked on one PC: three sessions in a row in the same two games (End, then Connect Again,
  twice), and a guest that closed its game and started again joining the host that kept running.
