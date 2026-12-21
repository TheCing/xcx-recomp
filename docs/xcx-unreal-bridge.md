# An optional Unreal renderer for XCX

Discussion draft for the Windows co-op branch, targeting XCX Definitive Edition 2.0.0.
This is a proposed experiment. The [preview](https://www.youtube.com/watch?v=k4_8DEsF7_Y)
shows the desired result but does not document how its creator connected the engines.

## What would actually run?

Launch XCX normally. Open a second window in Unreal. Turn the camera in XCX and the
second window should show the same view, initially with a grid and a capsule standing
in for the party leader. Walk toward Sayram Lake and the capsule should follow the
leader, including when the game decides the player is swimming. Close Unreal and
continue playing in XCX.

That small demo tests the most important assumption. Can we tell Unreal where the
player and camera were **for the same picture**? Once that works, we can replace
the grid with one patch of Primordia and check whether the shoreline lines up.

XCX owns input, movement, collision, AI, combat, saves, audio, game time and co-op.
Unreal draws what XCX reports. Give the capsule no movement controller, gravity or
collision response. Otherwise a small difference in terrain height could make the
two players appear to stand in different places.

~~~text
Controller ──► xcx.exe ──► Vulkan window (reference and fallback)
                  │
                  └──► local snapshots ──► Unreal viewer ──► second window
                                                ▲
     Local asset conversion ──► prepared meshes and materials
~~~

There are two jobs. **Prepare the scenery once** so Unreal knows what a particular
rock looks like. **Send changes during play** so Unreal knows which area is loaded,
where the camera is and which actors are moving. A position alone cannot tell
Unreal which model, outfit or animation to draw.

## Start with what this branch can already see

| Needed in Unreal | Existing XCX code | What still needs work |
| --- | --- | --- |
| Camera | [scene_camera.c](../runtime/scene_camera.c), `scene_camera_want_now` and `scene_camera_get` | Request capture while enabled. Read the view, projection and source frame together. Check freshness. |
| Leader and zone | [dev_warp.h](../runtime/dev_warp.h), `dev_warp_player_pos`, `dev_warp_player_facing` and `dev_warp_zone` | Reuse the reads only. Verify where in the update they are sampled. `dev_warp_zone` returns zero for open sea, on builds other than 2.0.0 and when the read fails, so carry validity separately. |
| Repeatable test views | [world_probe.c](../runtime/world_probe.c), the `cam`, `pos` and `spot` test commands | Record a reference view and repeat the same route in both windows. |
| Enemies | [coop_observe.h](../runtime/coop_observe.h), `XcxCoopEnemySnapshot`, and [coop_enemy_identity.h](../runtime/coop_enemy_identity.h) | An observed enemy has a position and type. We still need a complete list of visible actors, their models and their poses. |
| Original interface | [vk_lines.c](../runtime/vk_lines.c), `vk_lines_draw`, and [vk_exec_draw.c](../runtime/vk_exec_draw.c), `prepare_draw` | Target lines already draw under the interface. Verify where a whole replacement image could go. This does not establish a separate HUD texture. |

The co-op observations have thread and game-build restrictions. Copy values on the
validated actor update thread. Never let Unreal follow game pointers, call guest
functions or send co-op commands. A single-player session should work with networking off.

## Follow one frame from XCX to Unreal

1. **Sample the game.** On a supported build, copy the leader's position, facing,
   zone and validity into a short history indexed by game update. Record a monotonic
   timestamp. On a load, invalidate the scene and increment a scene counter, even
   when reloading the same map. Wait for a loaded field and a valid leader before
   resuming. A travel request alone does not prove that the destination is ready.
2. **Find the matching camera.** The Vulkan draw path in
   [vk_exec_draw.c](../runtime/vk_exec_draw.c) feeds `scene_camera_note_draw`.
   [scene_camera.c](../runtime/scene_camera.c) chooses a likely camera from those
   draws and publishes the previous frame. Even `scene_camera_now` can return an
   older camera. Log both clocks first. Trace which game update produced each
   submitted draw batch and carry that update ID through replay. Pair the camera
   with the saved leader sample for that update. Until the pairing is verified,
   label the result approximate. A fixed one-frame delay can fail under load.
3. **Publish a complete snapshot.** Start with a local recording under
   `build/xcx-bridge/` so a test can replay it without running the game ([The recording](#the-recording)). Then use a
   Windows shared-memory mapping per XCX process ([The transport](#the-transport)). One writer and one reader need no
   slot ownership: a sequence counter around a single snapshot is enough. The writer
   makes the counter odd, writes, then makes it even. The reader copies the snapshot
   and keeps the copy only if the counter was even and unchanged on both sides of the
   copy; otherwise it retries or keeps its previous frame. A triple buffer works too
   if copies grow large. XCX must never wait for Unreal.
4. **Draw the snapshot.** An Unreal C++ actor ([The viewer](#the-viewer)) reads a local copy on
   the Unreal game thread, validates it and moves a camera and leader proxy together
   before rendering. On a new scene, discard the previous proxies. When updates
   stop, mark the view stale and hide it. A restarted viewer can join from one
   complete snapshot.

### Smallest useful snapshot

| Group | Fields | Why |
| --- | --- | --- |
| Format | Magic, version, byte count, game build | Reject incompatible or truncated data before reading it. |
| Lifetime | Session ID, scene counter, zone, loaded flag | Distinguish restarting XCX, fast travel and reloading the same save. |
| Timing | Sequence, game update ID, render frame ID, sample time, validity flags | Detect dropped, stale and unpaired observations. |
| View | 12 view floats, 12 projection floats, active viewport rectangle and target size | Preserve camera orientation, zoom and framing, including letterboxing. The 24 floats are what `scene_camera_get` returns: world-to-view rows 0–2, then projection rows 0–2. The projection's row 3 is always (0, 0, −1, 0), so nothing is lost. |
| Leader | Three position floats and facing in degrees | Draw an oriented proxy and check turns. |

Define fixed-width fields, byte order and offsets explicitly. Keep the first
format free of pointers, game memory dumps, meshes and network packets. The
viewport must come from the draw context alongside the camera. The existing
24 floats alone do not describe where the image sits in the window.

### Make the two views agree

Use [world_probe.c](../runtime/world_probe.c) and its `cam_read` function as the reference for recovering the
camera position and look direction. The view matrix maps world points into camera
space. Its translation (the fourth value of each row) is **not** the camera
position. For an orthonormal rotation R and translation t, the camera is at
`-transpose(R) × t`.

XCX's world appears to be right-handed with +Y up. The camera looks down its own
−Z axis and the projection's last row is (0, 0, −1, 0), as in OpenGL. Unreal is
left-handed with +Z up, so the conversion must flip one axis. A plain reordering
such as `(z, x, y)` keeps the handedness and would draw the world mirrored. Start
by testing

~~~text
UE (X, Y, Z) = 100 × XCX (z, −x, y)
UE yaw       = −facing
~~~

assuming one XCX unit is a metre. The leader helpers report zero degrees toward +Z
and 90 degrees toward +X. Seen from above, that heading turns anticlockwise, while
Unreal's yaw turns clockwise, hence the minus sign. Check both headings, a vertical
jump, a measured distance and a known left/right landmark pair before adopting the
mapping. Apply the same basis to camera directions, geometry and actors. Scale
positions only. Because the basis flips handedness, triangle winding reverses:
swap two indices per triangle when converting meshes, and check normals.

Project three fixed, non-collinear landmarks into both windows. Compare screen
coordinates at the centre and edges, then repeat after zooming and changing aspect
ratio. A constant sideways reversal suggests an axis error. Increasing error near
the edges suggests a projection or viewport error. Drift only during movement
suggests a timing error. Disable camera smoothing and temporal jitter for calibration.

## From a capsule to a playable scene

**One shoreline.** Pick a rock, a stretch of beach and a waterline at Sayram Lake.
Identify their source meshes, material bindings and placement transforms from the
user's local data. Verify one placement against Vulkan before automating conversion.
Cache by game build and asset ID. Reuse one mesh for repeated placements. Keep all
converted assets, Unreal imports, recordings and cooked output under ignored
`build/` or `generated/`. Only authored tools, schemas and synthetic tests belong in Git.
Finding those bindings and placements is an open research task. The model
container is partly charted already: [facial-hair-mod.md](facial-hair-mod.md) reads
the Definitive Edition MXMD layout as documented in the MIT-licensed xc3_lib project
(`xc3_lib/src/mxmd/legacy.rs` and `msrd.rs`). xc3_lib also reads XCX's world map
(`map/ma9990.wismhd`, version 10011, in `xc3_lib/src/msmd/legacy.rs`, `MsmdV11`), and
xc3_model turns it into map and prop models with their placements; its collision
reading is unfinished, and for XCX it skips the map's environment model, which holds the sea
([How the game draws the sea](#how-the-game-draws-the-sea)). Its exporter, xc3_gltf, writes
the whole world at once. Milestone 4 used the game's collision instead
([The shoreline sample](#the-shoreline-sample)). Copied code keeps its header and gets
a row in `THIRD_PARTY_NOTICES.md`.

**One enemy.** Start with a marker for a known local enemy. Give each observed
spawn a bridge ID scoped to the session and scene, with a generation for handle
reuse. Verify spawn, movement, death, despawn and return after travel. An enemy
type can occur many times. A missing observation during a partial scan does not
prove despawn. Clear absent actors only after a complete census or explicit removal.
Next resolve one model and capture its final bone transforms with a verified
bone order and bind pose. The same work will be needed for party gear and Skells.

**The original HUD.** Use the preview's [nighttime lake scene](https://www.youtube.com/watch?v=k4_8DEsF7_Y&t=170s)
as a test case. A level label can appear while the corresponding enemy is invisible.
Check the label against the same actor in Vulkan and Unreal during a camera turn.
Keep the game's menus, minimap, targeting and controller handling in XCX.

**One output window.** Investigate sending a completed Unreal color image back to
Vulkan before the game's interface draws. First substitute a test pattern and
check the HUD, pause menu, fades and battle overlays. Then test GPU image sharing,
format, color space, synchronization and frame IDs on the chosen graphics backends.
A late image paired with a fresh HUD will make labels slide. Keep the original
frame whenever the match fails. Depth-dependent effects need compatible depth or
their own replacement. Keep unsupported scenes on Vulkan.

**Reducing duplicate work.** Two renderers cost GPU time. Measure Vulkan alone,
capture alone and both windows on the same route. Track frame time, snapshot age,
drops and GPU memory. Only then investigate skipping individual passes. Removing
scene draws can also remove the camera source, depth, effects or textures used by
the interface. Preserve the required observations before skipping GPU work and
prove fallback still works. A second window alone provides no performance win.

## The recording

Milestone 1 exists: [xcx_bridge_record.c](../runtime/xcx_bridge_record.c) writes one sample per game update while
`XCX_BRIDGE_RECORD` names a folder, and [xcx_bridge_read.py](../tools/xcx_bridge_read.py) reads it. Off by default:
unset (or `0`), the update hook and each GPU submission test one global, the scene camera is not asked for and no
file is made. XCX DE 2.0.0 only, the one build with the update hook and the leader and zone reads; another build logs
that it records nothing.

~~~powershell
$env:XCX_BRIDGE_RECORD = "C:\xcx-recomp\build\xcx-bridge"   # an absolute path: the game runs in its own folder
~~~

Each run writes `xbr-<date>-<time>-<pid>.xbr`, a plain sequence of 288-byte samples (version 2; readers still take
version 1's 232-byte samples, which have no enemy). The field table, offsets and
flags are in [xcx_bridge_format.h](../runtime/xcx_bridge_format.h), all little-endian, no pointers and no game memory.
Every sample repeats its magic (`XBRS`), version, size and game build, so a reader rejects a foreign or cut-off record
before it reads a field, and the same record can later be a shared-memory snapshot. Per sample:

| Group | Fields |
| --- | --- |
| Format | magic, version, byte count, game build |
| Lifetime | session ID (random per run), scene counter, zone, flags (`loaded`, `zone` read, ...) |
| Timing | sequence number, the leader's game update ID, the camera's two update IDs (below), render frame ID, monotonic ns of the leader sample and of the camera, samples dropped before this one |
| View | the 24 floats of `scene_camera_get`, the viewport the scene's draws set (before upscaler jitter) and the render target's size |
| Leader | `dev_warp_player_pos` and `dev_warp_player_facing`, each with its own validity flag |
| Enemy | one followed enemy ([The enemy](#the-enemy)): track number, flags, handle, data ID, level, HP, position, spawn key, the update of its last observation |

**Clocks.** The game update ID counts the game's frame updates since recording began. The leader is sampled at the
update hook's entry (dev_warp.c `rt_dev_warp_frame`), so sample *U* is the state the updates before *U* left. The
render frame ID counts presents. Each GPU submission carries two update IDs through the replay
(vk_backend.c `vk_be_submit`, scene_camera.c `scene_camera_submit_update`): the update it was queued in, and the update
in which the game's render job recorded the command lists it replays (render_lists.c `rt_render_job` and
`rt_render_list_flip` stamp the job's slot and hand it on at the flip). The camera found in its draws keeps both.

**Pairing.** In every recorded run the two IDs are equal: the job records a frame's lists and the render thread
submits them within the same update. A sample pairs the leader of update *U* with the camera of update *U* (flags
`paired` and `approx`). A leader sample waits up to four updates for its camera; after that it takes the newest
camera without `paired`. The pairs stay marked approximate: the IDs prove which update recorded the draw batch, but
not at what point of that update the job read the camera and the actors. What was measured (route below, 64 s, 3,823
samples):

- The camera's values match the world probe's `cam:` lines exactly: 3,315 of 3,562 lines were found in the recording
  with the same position and look, and yaw, pitch and field of view differ by at most 0.005° (print rounding). The
  rest are frames the recorder did not sample (26 gaps in the render frame IDs, when two frames fell in one update)
  and frames during loads.
- The leader matches the probe's `player` while standing (0.001, print rounding) and turning (exact). While running
  the probe's leader is exactly one update of movement ahead (0.43 units at that pace): the probe reads the leader when
  it logs, the recording takes the leader of the camera's update. Larger differences appear only on teleport and load
  frames.
- A warp of 60 units within the zone: the first leader sample at the new place is update *U*, the first camera there
  was recorded in update *U* + 1. The game's camera follows the leader one update late. In the update the warp is asked
  for, one frame's camera sat at the target before the leader moved, so a teleport is not a clean timing mark on its
  own.

To verify the pairing, find a mark in the picture itself: a landmark whose screen position follows the leader, with
the camera fixed. Until then `approx` stays set; the raw IDs are recorded, so a reader can pair again with another
offset.

**Scenes.** The field counts as loaded while the game is in the world, the leader is present and the party's ready
flag (main+0x1df5950 bit 0) is set. Each time it becomes loaded the scene counter goes up and a `scene_start` sample
marks it. That happens for a fast travel, for the game's map jump that reloads the same map, and for a save load. A
camera whose submission was queued before the scene began is never attached to it, and samples during the load carry
no camera and no leader. The first scene can begin while the zone still reads 0; the zone flag says only that the read
worked, since the open sea is zone 0 too.

**Checks.** `tests/xcx_bridge_test.py` writes synthetic samples through the header (`tests/xcx_bridge_check.c`) and
reads them back: offsets and byte order, the camera as `cam_read` derives it, scene starts, a stale camera, a cut-off
last sample, and the refusals of a wrong magic, version or size. In the game, the plan
`tools/input/plans/xcx_bridge_route.txt` stands, runs, turns, runs while turning, warps 60 units, warps 600 units (a
reload of the map) and fast travels, with the world probe logging the camera every present:

~~~powershell
python tools/run_game.py <build> --plan tools/input/plans/xcx_bridge_route.txt --fast-title --env XCX_BRIDGE_RECORD=<absolute folder> --env XCX_CAM_LOG=1 --env XCX_AUDIO=none --env XCX_VOLUME=0 --expect "xcx bridge: scene 3 begins"
python tools/xcx_bridge_read.py <recording>.xbr                       # summary; exit code 1 if a check fails
python tools/xcx_bridge_read.py <recording>.xbr --probe <run>/xcx.log # against the world probe
python tools/xcx_bridge_read.py <recording>.xbr --lag                 # the camera's delay after a teleport
~~~

### The enemy

The recorder follows one enemy at a time ([xcx_bridge_enemy.h](../runtime/xcx_bridge_enemy.h), read by
[xcx_bridge_enemy.c](../runtime/xcx_bridge_enemy.c) in the same update as the leader): the first enemy the party leader
targets, kept by its handle after the target moves on. The reads are the co-op observers' (coop_observe.c
`xcx_coop_observe_enemy`, `xcx_coop_observe_enemy_actor`), which only read and recheck every pointer and handle after
the copy.

- **Tracks.** Each enemy followed gets the next track number of the run, never reused. A handle the game hands out
  again starts a new track, so a viewer keyed by track never brings an old proxy back.
- **Seen, not seen, gone.** `seen` marks an update whose observation passed; without it the values are those of the
  last observation (its update is recorded). A failed read is not a despawn. A track ends (`gone`, its last sample)
  only when the game's handle table no longer maps the handle to the actor the track began with, or the scene ends.
  Then the leader's next target begins the next track.
- **Spawn key.** The enemy's spawn record (bank, ordinal) from coop_enemy_identity.c
  `xcx_coop_enemy_identity_for_actor`, looked up once at the start and every 60 updates until found. That lookup
  refuses an enemy whose spawn record has several members (status 13 in the log), which is most enemies of the test
  place: one of three tracks there had a key.
- **Checks.** `xcx_bridge_read.py` lists each track and checks its rules: one start, one handle, one key, nothing after
  its end, no gap. `--mark-enemy <game shots> <out>` draws the recorded enemy through the recorded camera on the game's
  own frames (`XCX_SHOTS`), a ring at its feet.

The plan `tools/input/plans/xcx_enemy_track.txt` targets an enemy on Sayram's north-east plain, leaves 480 m (no
load), comes back and targets again, map-jumps away and back among the grazing Suids, and fights the enemy it targets
there to its death. In the run of 21 December 2026 (184 s, no check failed):

| Track | Enemy | How it ended |
| --- | --- | --- |
| 1 | data ID 2019, level 8 | its handle stopped naming it one update after the party left (the game removed it) |
| 2 | data ID 1986, level 9 | the map jump's load |
| 3 | data ID 1998, level 10 | HP 8,606 down to 0 (`depleted`), then its handle stopped naming it when the game removed the body, 1,300 updates after the target |

On the marked game frames the ring sits under the game's own target marker and, in the fight, under the damage numbers.
Where the Suids graze changes from run to run (50 to 150 m north of the viewpoint), so the plan walks toward its target
in bursts; in earlier runs the enemy targeted before the fight once carried a spawn key (2:1688), the others none.

Not yet shown: meeting the same spawn again after a return. Each return targeted the nearest enemy, a different one,
and the spawn key that would tell is missing for most enemies here.

## The transport

Milestone 2: with `XCX_BRIDGE_SHARE=1`, each XCX process keeps its newest sample in a named shared-memory block,
and [xcx_bridge_live.py](../tools/xcx_bridge_live.py) follows it live. It works alongside `XCX_BRIDGE_RECORD` (the
same samples go to both) or alone, on 2.0.0 only, and like the recorder it costs nothing while unset. The block is
made once at start ([xcx_bridge_share.c](../runtime/xcx_bridge_share.c)); each update then copies one encoded sample
into it, with no allocation, no lock and no wait.

The block is named after the process: `Local\xcx-bridge-<pid>` on Windows (a pagefile-backed mapping that goes when
the last process holding it lets go), `/xcx-bridge-<pid>` elsewhere (`/dev/shm`; a crashed game leaves it behind,
so readers check that the pid still runs). A co-op host and guest on one PC each have their own. The layout is in
[xcx_bridge_share.h](../runtime/xcx_bridge_share.h): a 64-byte header (magic `XBRM`, version, header, block and
sample sizes, the writer's pid and session, an open or closed state, the sequence counter and the publish time),
then one sample in the recording's format.

One writer and any number of readers share it through the sequence counter. The writer makes the counter odd,
copies the sample in, then makes it even. A reader copies the sample and keeps the copy only if the counter was even
and the same before and after; otherwise it tries again or keeps its last sample. The writer never looks at a reader,
so a slow, stalled, killed or missing reader only misses samples.

~~~powershell
python tools/xcx_bridge_live.py              # the first game with a block, then the next one after it exits
python tools/xcx_bridge_live.py --pid 1234   # one process; --list shows every process with a block
~~~

The reader refuses a block whose magic, version or sizes it does not know, and a sample that fails the recording's
checks. With `--check` it exits 1 if a sample goes backwards. At the end it prints the samples it kept, those the
game published that it never saw, and the copies it turned down because the game was writing.

**Checks without the game.** `tests/xcx_bridge_share_test.py` builds `tests/xcx_bridge_share_check.c` with the real
writer code and runs:

- A writer thread publishing as fast as it can against a reader that pauses in the middle of each copy: 20,000 kept
  copies, none torn, and many turned down. As a control, the same paused copy without the counter tears.
- The Python reader against a writer at 500 samples a second, with the same pause: none torn, the control tears.
- A reader killed and another started on the same block, a writer that exits and another that starts (the reader
  follows both), and a block with a wrong version or sample size, which is refused.

**In the game** (standing still, the perf log on, the reader looking 240 times a second): with the reader attached
for 30 s in the middle of a run it kept all 1,740 samples the game published, missed none and turned down 8.
Frame times did not change: 57.3, 58.4 and 59.2 fps before, during and after it in one run, as the scene settled;
59.9 with the reader and 59.6 without in a second run where the reader came first. One 344 ms frame fell inside the
first run's reader window and did not come back in the second. The recording made alongside was whole: 7,659
samples, none dropped, the same session as the block.

Not yet checked: the POSIX side (`/dev/shm`) has not been built or run; the CI test list runs the test on Linux too,
which will be its first run. A co-op host and guest sharing at the same time has not been tried (the names differ by
pid).

## The viewer

Milestone 3: an Unreal plugin, [unreal/XcxBridgeViewer](../unreal/XcxBridgeViewer), that follows a running game
(the transport above) or plays a recording, and draws what the samples say:

- A camera at the game camera's position and orientation, with the game's own projection matrix. The plugin's local
  player ([XcxViewerLocalPlayer.cpp](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Private/XcxViewerLocalPlayer.cpp),
  `GetProjectionData`) swaps it into the view, so the off-centre terms carry over as well as the field of view and
  aspect ratio.
- A magenta capsule (0.35 m radius, 1.8 m tall) at the leader's feet, turned to its facing, with a cyan nose 0.6 m
  in front of it at 1.2 m. It has no collision, physics or gravity.
- The enemy the recorder follows ([The enemy](#the-enemy)): an orange sphere (0.3 m radius) 2 m above its feet, with
  a thin brown line down to them. It is dark orange in a sample that did not observe the enemy (the position is
  its last observation) and grey once the enemy is depleted. Each track gets a proxy of its own
  (`AXcxViewerActor::ShowEnemy`), made when the track first shows and removed with its last sample (`gone`) or when
  another track takes its place. Nothing of an old track carries over to a new one, even with the game's handle
  reused. The status line names the track, its handle and position, and whether it was observed.
- A 1 m ground grid and four landmarks around the anchor, which is where the leader stood when the scene began.
  The landmarks are spheres 3 m toward +x (red) and −x (green), 2.5 m up (blue) and 3 m toward +z (yellow), all in
  XCX coordinates. Red and green are the left/right pair.
- A status line. It says "no game connected" while no block is found, "STALE" when the game has published nothing
  new for half a second, and "(loading)" while the field is not loaded. The capsule hides while stale or loading.
  On a new process, session or scene the anchor is set again.

The conversion is the one proposed in [Make the two views agree](#make-the-two-views-agree):
`UE = 100 × XCX (z, −x, y)` and yaw `= −facing`. The tests below found it right: no mirror, a metre per unit, and
the right heading. Unreal's camera is built from the game camera's forward and up vectors. Because the basis
change flips handedness, the game's camera right becomes Unreal's camera right. The reader uses the same
sequence-counter check as `xcx_bridge_live.py`, finds `xcx.exe` processes by name, and follows a game that exits
and starts again. It also refuses a block with a magic, version or size it does not know.

By default the viewer draws flat colours with post-processing off, so there is no anti-aliasing, motion blur or
exposure (`-XcxLit` turns them back on). It also caps itself at 60 frames a second (`-XcxMaxFps`): uncapped, the
nearly empty scene ran at about 700 frames a second, and the game, sharing the GPU, dropped from 58 updates a second
to 49 in one run and to 12 in another.

**Setup.** Unreal Engine 5.9 and Visual Studio 2022 with the C++ game workload. The host project lives outside
the repository, by default in `D:\UnrealProjects\XcxViewer` (`--project` or `XCX_UE_PROJECT`; the engine is
`--engine` or `XCX_UE_ENGINE`). [xcx_viewer.py](../tools/xcx_viewer.py) writes it and copies the plugin's source
into it, so Unreal's `Binaries`, `Intermediate`, `Saved` and `DerivedDataCache` never land in the repository. Unreal's
build tool refuses to build while an Unreal editor with Live Coding is open; close the editor first.

~~~powershell
python tools/xcx_viewer.py build                          # write the host project, copy the plugin, build it
python tools/xcx_viewer.py run                            # live: the first xcx.exe started with XCX_BRIDGE_SHARE=1
python tools/xcx_viewer.py run --replay <file.xbr>        # a recording
python tools/xcx_viewer.py axis                           # the synthetic axis test (below)
~~~

The viewer's options (`-XcxPid`, `-XcxShots`, `-XcxShotSeqs`, `-XcxShotEvery`, `-XcxFrameLog`, `-XcxSeconds` and
the rest) are listed in [XcxViewerActor.h](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Public/XcxViewerActor.h).
Each screenshot is saved with the sample it shows, so `xcx_viewer.py measure` can project the same markers with the
game's matrices on its own and compare. The measurement leaves out a marker the capsule covers or touches, because
its centroid would move. It measures the enemy's sphere only when it is observed and not depleted (full orange), and
tells orange from red by hue: the sphere's shaded rim has red's low green but orange's ratio of green to red.

**Checks without Unreal.** `tests/xcx_viewer_test.py`, run in CI, checks four things:
- The plugin's copy of the sample and block offsets matches the C headers.
- The viewer's camera and projection maths, done again in numpy, put random points within 0.01 px of where the game's
  matrices do.
- A basis that keeps handedness swaps left and right.
- The screenshot measurement finds markers to a fraction of a pixel, and fails a mirrored picture.

**The axis test** (`xcx_viewer.py axis`, run here, not in CI) replays four synthetic samples in Unreal:
- a plain view;
- a view from the left with a rolled camera;
- a wide view from above;
- an off-centre projection.

It screenshots each one at 1920×1080. All 17 markers the capsule leaves clear land within 0.42 px of where the game's
matrices put them. Since milestone 5 an enemy stands in three of the views (the third depleted); the run of
21 December 2026 found 18 markers, the two orange spheres among them, within 0.42 px, and the depleted sphere grey
where it belongs. With a mirrored basis the red and green landmarks would trade sides, hundreds of pixels off.

**Live, beside the game** (one muted game, standing for 70 s, then a camera turn and a run while turning;
[xcx_viewer_live.txt](../tools/input/plans/xcx_viewer_live.txt)):

- Static error, against the game's matrices: across four runs the still screenshots had a worst error of 0.94 px
  (75 markers in 35 screenshots), 0.66 px (112 markers in 56), 0.68 px (54 markers in 27) and, with the final
  build, 0.70 px (70 markers in 35). That is under the 2 px aim.
- Against the game's own picture: one still game frame with the viewer's frame laid over it
  (`xcx_viewer.py overlay`). The capsule wraps the party leader from the feet to the top of the head, and stands
  where the character stands. This check is by eye; no point in the game's picture has a measured position.
- Moving error: in every viewer frame the camera it drew was the one the game had finished drawing at that moment,
  or at most one game update older. For scale, one update of camera motion moves the landmarks by a median of
  1.3 px (p95 about 30 px while turning). A moving screenshot can still be off by up to 26 px, because it may be
  taken a frame away from the sample saved with it. Both programs' time from a finished frame to the screen is not
  measured.
- The game's frame rate with the capped viewer attached: 57.6 fps before the viewer started and 59.6 with it (the
  scene was still settling, as in milestone 2). The game's update rate in the same run was 58.6 and 59.6 a second.

- Stale state: the game's main menu (+) does not stop the samples; the game publishes one an update throughout,
  with the leader standing where it was. To stop them with the game still running, the run suspended the game's
  process for 4 s. The viewer said STALE once nothing new had come for 0.5 s, hid the capsule, and was live again
  on the first sample after the game resumed. Every change of state is also written to the viewer's log.

**The enemy, beside the game** (milestone 5): the viewer replayed the enemy test run of 21 December 2026
([The enemy](#the-enemy)) and shot 14 samples across its three tracks: observed, depleted, each track's last sample and
one with no track. Its log shows one proxy made and removed per track, removed exactly at the `gone` sample. The
orange sphere landed within 0.2 px of the game's matrices in all five shots where it was clear of the capsule and in
front of the camera. Laid over the game's own frames, it sits on the game's target marker, behind the Skell in one,
and on the enemy taking the damage numbers in the fight. Two landmark measurements in that replay fail for reasons
of the landmarks, not the enemy. The party stood 480 m from the anchor in one shot, so the landmarks were too small to
find. In two others the red landmark was cut by the picture's edge, which moves its centroid.

**The enemy, live** (milestone 5): two runs of the enemy test plan, the game muted and sharing its samples, with the
viewer following it and taking a screenshot every 1.5 s. In both, the viewer made and removed each track's proxy at
exactly the samples where the game's recording begins and ends the track (three tracks a run).
- In the first run (93 screenshots) the plan's fight missed: the enemy targeted after the map jump stood 140 m off,
  beyond the walk. The orange sphere measured within 1.33 px of the game's matrices in 46 still screenshots, and
  within 1.12 px in 13 moving ones.
- In the second (35 screenshots) the party fought the third track's enemy to its death. The sphere measured within
  0.47 px still and 0.49 px moving. Most fight screenshots leave it out: the enemy stood beside the leader, touching
  the capsule. Laid beside the game's nearest frames, the sphere rose with the enemy when the party launched it into
  the air, stood just above the capsule with the enemy behind the leader, and turned grey (depleted) as the enemy
  filled the camera. The viewer drew the game's camera with a median age of 8.9 ms, at most two game updates behind.
- Every failed measurement in the two runs (45 and 43) was a landmark. Some were cut by the picture's edge, and others
  were found too small to measure with the party some 450 m from the anchor after the plan's warps. None was the
  enemy.

Not yet checked:
- Letterboxed or non-16:9 windows. The viewport rectangle is assumed to fill the target, as it did in every run.
- Two games at once (host and guest). The viewer follows one process, the first it finds or `-XcxPid`.

## The shoreline sample

Milestone 4: one patch of the world, converted from the user's game files and drawn by the viewer in its place, then
compared with the game's own pictures. The doc above names Sayram Lake; the sample is the sea beach south-west of the
start instead (around x −1230, z 4500, zone 1501), which a warp reaches and whose collision was already charted.

**What is drawn.** The game's collision, not its drawn models:
[xcx_shoreline.py](../tools/xcx_shoreline.py) `export` reads the region collision files `map/mapcoli/*.wihkar` with
[map_pieces.py](../tools/map_pieces.py) and [havok_mesh.py](../tools/havok_mesh.py) (the layout in
[map-mods.md](map-mods.md)), places each mesh instance by its rotation, scale and translation, and keeps the triangles
within a radius: bodies named `ground` as the terrain, `lodNoDoll` and `lodNoInner` as rocks, cliffs and trees. Bodies
named `wall` are left out; their sections use another layout and decode to nonsense. The file it writes (`.xsm`, made
from the game's data) goes outside the repository: the host project's `GameData` folder. The viewer loads it with
`-XcxSample=<file>` as a procedural mesh in flat colours (sand, grey, sea) and hides the grid and landmark
spheres while it is shown. The sea in it is the game's own pair of sea meshes, the surface at −80 and a dark floor at
−115 ([How the game draws the sea](#how-the-game-draws-the-sea)); the export checks that the surface lies at the height
of the collision's sea plane. With `-XcxSea` the surface gets the game's water shader instead of a flat colour
([The sea in the viewer](#the-sea-in-the-viewer)). For the beach, `--at -1230,4500 --radius 200` gives 311 ground and 7,321 rock triangles.
The terrain's triangles are large (tens of metres), so a triangle counts when its box reaches into the radius.

**Where the water is.** The collision files have no water body. Four measurements agree on a flat sea at −80:
- The sea-wide file `ma00a_grd` holds two flat `ground` planes over the whole world, at −80 and −130. The export
  checks the drawn surface against the upper one.
- A party warped over the open sea ([xcx_water_probe.txt](../tools/input/plans/xcx_water_probe.txt)) dips to −81.52,
  then floats at exactly −80.988 at three places: a swimmer is held 0.99 m below the surface.
- Fitted to a game frame of the beach, the collision's contour at height h meets the game's own sand-water edge best
  at h = −80.05 (median error 0.98 px over 19 points; the contour moves about 30 px per 0.1 m there).
- The drawn terrain: xc3_gltf (xc3_lib at 0cf41b7) exports the world map, `map/ma9990.wismhd`, in about 10 s as a 3.3 GB
  glTF, in the game's coordinates (its terrain vertex nearest the test's viewpoint is at −79.07, the collision there
  −79.08). Within 200 m of the beach the seabed material (`ma02a_UnderSea`) never rises above −80, and the other terrain
  has 342 vertices at exactly −80 and 1 of 1,241 below it: the shore is modelled to meet the water at −80.

The sea's surface is not among the models the export holds: its 437 placed models with water materials
(`ma02a_WaterLake01`, `WaterRiver01`, `WaterPond01` and others, named for lakes, rivers, ponds and falls) lie
elsewhere; none is over the beach. The sea is the map's environment model, which xc3_model skips for XCX
([How the game draws the sea](#how-the-game-draws-the-sea)); its surface is at −80 too.

**The test.** [xcx_shoreline.txt](../tools/input/plans/xcx_shoreline.txt) loads the beach three times: a map jump to
the spit at (−1225, 4640), a short warp to the viewpoint (−1235, 4468), two camera angles (A: yaw −75, toward the
rocks along the shore with the sea behind; B: yaw −12, north across the rocks), then twice a map jump to the start and
back. The short warp matters: a map jump sets the player's Skell down a few metres from the party, where it filled
the picture in the first runs; a short warp leaves it behind. The game ran with the bridge shared and recorded and with
full-size shots every 2 s; the viewer ran live beside it with `-XcxShots`, one shot a second.
`xcx_shoreline.py measure` pairs each still viewer shot with the game's shot of the same camera and measures:

- the waterline: the first sand row under water, column by column, in both pictures (game by colour, viewer by its
  flat colours); the median of the differences;
- rocks: the three largest rocks in the viewer's picture; for each, down each column, the strongest change of colour
  in the game's picture within 12 rows of the viewer's top edge and of its bottom edge (columns with a character or
  shadow across the edge are skipped); the median offset of each edge, positive when the game's edge is lower;
- the feet: the leader's height against the collision under it, in metres and in pixels on screen.

It exits 1 when a waterline, a rock's bottom edge or the feet are off by more than 4 px. Rock tops are reported, not
checked: a collision shape is a hull around the drawn rock and stands above it in places.

**Results** (1920×1080; the run of the plan above; columns in brackets; rocks as bottom/top in px):

| View | Game frame | Waterline | Rocks | Feet |
| --- | --- | --- | --- | --- |
| spit, load 1 | f02089 | 0 (262) | −1/+3.5 | 4 mm below, 1.1 px |
| A, load 1 | f02325 | 0 (1386) | −1/+7; 0/+2.5 | 4 mm below, 1.0 px |
| B, load 1 | f02912 | 0 (498) | 0/+3; 0/+7; 0/+1 | 4 mm below, 1.0 px |
| spit, load 2 | f04201 | 0 (247) | +3/0 | 4 mm below, 1.1 px |
| A, load 2 | f04436 | 0 (1219) | −1/+7; 0/−1 | 4 mm below, 1.0 px |
| spit, load 3 | f05724 | 0 (213) | −1/+1 | 4 mm below, 1.1 px |
| A, load 3 | f05960 | 0 (1177) | −1/+7; 0/0 | 4 mm below, 1.0 px |
| B, load 3 | f06430 | 0 (519) | 0/+5; –/−2; 0/+4 | 4 mm below, 1.0 px |

The waterline matches to the pixel at both angles and after every load, and the leader stands on the collision ground.
Rocks meet the sand within 1 px except one small rock at 3 px; their tops sit up to 7 px above the drawn rocks, the same
after every load. Each reload gave the same numbers within a pixel or two, and the viewer set a new anchor for each
scene. Angle A shows two rocks, B three.

Not yet checked:
- Drawn models: the sample is collision only. The game's map and prop models and their materials are not converted,
  though xc3_gltf exports them.
- The sea's look is compared by eye and by mean colour only ([The sea in the viewer](#the-sea-in-the-viewer)); the
  waterline test uses the flat colours.
- Other places: only this beach. Sayram Lake and other water may sit at other heights.

## How the game draws the sea

The sea is two meshes of the map's environment model, the one model in the world map's `env_models` list. It lies in
the first block of `map/ma9990.wismda` (block name `fix.temp_wi`, 4,481,024 bytes unpacked), and the stream entry
that points at it is at 0x36d8 in `ma9990.wismhd`. xc3_lib reads the block (`SkyModelData` in
`xc3_lib/src/map/legacy.rs`), but xc3_model's XCX loader (`MapRoot::from_msmd_v11` in `xc3_model/src/map.rs`)
leaves environment models out; only its Xenoblade 2 and 3 loader calls `load_env_model`. That is why the xc3_gltf
export has no sea. Besides the two sea meshes, the model holds the sky: 11 meshes with clouds, sun, galaxy and a
planet. The model has 19 textures of its own.

| Mesh | Material | Vertices | Height | Pass | Look |
| --- | --- | --- | --- | --- | --- |
| 0 | `lambert1` | 559, stride 20: position, colour, normal | −115 | opaque, into the G-buffer | vertex colour (17, 34, 61): the deep water seen through the surface |
| 12 | `SEA_01` | 559, stride 32: position, UV, colour, normal, tangent | −80 | translucent, after lighting | the water surface |

Both use the same 2,958 indices (986 triangles): an octagon about 43 km across (x −21,497…21,430, z −21,716…21,626)
that covers the whole map, with finer triangles in the middle and a few holes cut in it. Its UVs are the world
position over 3 plus a fixed offset (u = x/3 + 11.74, v = z/3 + 15.48), normals point straight up and tangents along
+x. The game draws it in world coordinates with an identity model matrix, every frame wherever the camera is.

`SEA_01` (blend mode Blend, back faces culled, depth test less-or-equal) binds five of the model's textures. The
fragment shader reads them, and three of the game's screen targets, as follows (slots as the frame dump lists them):

| Slot | Texture | Size, format | Use in the shader |
| --- | --- | --- | --- |
| 0 | `WATER_REF01` | 32×32 BC1 | reflection colour, looked up by the reflected view direction |
| 1 | `MA00A_WAVE_DEPTH` | 256×256 BC1 | large-scale colour, on the slowest UV layer (scale 0.001) |
| 2 | `FRACTALL2_NRM` | 512×512 BC5 | the wave normals, four samples on four scrolling UV layers |
| 3 | `VIEW01TS_ALPHA` | 1024×1024 BC1 | a mask: how much two of the four normal layers count |
| 4 | `MA00A_WAVE02` | 256×256 BC3 | wave detail, three samples on three more layers |
| 5 | the scene depth (RGBA8) | 1920×1080 | the water depth behind each pixel |
| 6 | a scene target (RGBA8) | 1920×1080 | read twice and blended |
| 7 | the lit scene, half size | 960×540 | what the water refracts |

Its material animation (group 2, nine entries) scrolls nine UV layers linearly, one texture repeat per 2,000 to
8,000 frames (67 to 267 s at 30 fps), some along u and v separately, looping. The game passes them to the shaders as
nine 2×4 UV matrices with scales from 0.001 to 0.5 (uniform block c4). The fragment shader blends the four normal
samples and moves the screen position by the normal (by up to 0.7, clamped by the support buffer) to read the lit
scene behind the water. It mixes a shallow colour (0.12, 0.45, 0.37) toward a deep one (0.05, 0.09, 0.10) by the
depth of water behind the pixel. Then it adds the `WATER_REF01` reflection, tinted, and a specular highlight toward
the light directions, and writes the HDR target. The sea height −80 is in its uniforms too (c3[33].x and c6[5].x).

How it was found, with the frame dump ([testing.md](testing.md), "What a draw is"): in a capture at the beach, hiding
each translucent draw after lighting in turn (`XCX_DRAW_HIDE`) found the surface (guest vs `f3a64d0b694997f8`, fs
`78f31370f5b16763`); without it, what lies under the surface shows, the seabed near the shore. Both sea draws are
made at `main+0x98ecf0` from `main+0x9a9234` (`XCX_DRAW_CALLERS=3`), which is called from two functions, returning to
`main+0x9ac83c` and `main+0x9aca2c`. Each walks a list of models at +0x420 of its object; which one draws which pass
was not checked. `XCX_DUMP_MESH=2958` saved both meshes, and their bytes are those of the block above. The block was read with a small program on xc3_lib that prints the models, materials, animations and vertex
layouts and writes the textures as PNG; it and its output stay outside the repository.

### The sea in the viewer

The viewer draws the sea with the game's own meshes and shader, not an imitation:

- `xcx_shoreline.py export` reads the environment model ([xcx_envmodel.py](../tools/xcx_envmodel.py), our reading of the
  block's layout, checked against xc3_lib) and writes both meshes whole into the `.xsm` as two parts of their own,
  kinds 2 (surface) and 3 (floor).
- `xcx_shoreline.py sea --romfs <romfs> --frame <capture>/passes.txt --out <dir>` writes `sea.json` and the five
  textures as the game's Mibl files (`.witex`). xc3_tex (xc3_lib's converter, built outside the repository) turns
  each into a PNG: `xc3_tex <name>.witex <name>.png`. `sea.json` holds the UV mapping (fitted to the mesh's UVs,
  exact to 1e-2), the nine UV layers with their scroll tracks, the vertex colour, normal and tangent (the same on
  every vertex) and the uniforms of the sea draw in a frame dump made with `XCX_DUMP_UBO=1`: the colours as the time
  of day sets them, the two lights, the fog. The view-space directions among them are turned into world space with
  that frame's camera.
- `-XcxSea=<dir>` makes the viewer build a translucent, unlit material from them at start
  ([XcxSea.cpp](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Private/XcxSea.cpp) `XcxSea::Build`): two custom
  HLSL nodes that follow the game's fragment shader step for step, with the numbers from `sea.json` written into the
  code. Nothing is imported into the host project. The editor's material and texture compilers make the material and
  the textures' mips at load, which `UnrealEditor.exe -game` allows.

What the material does, in the game's order: the sea's UV from the world position; eight scrolled layers; four
normal-map samples blended by the mask; the refracted scene read where the normal moves the screen position; the
scene under the water tinted toward the shallow and deep colours by the water's depth (scene depth minus pixel depth);
the reflection texture looked up by the reflected view direction; the wave colour lit by both lights; specular
highlights; a blend by depth and wave alpha; the fog; alpha from the water's depth. It shades in world space where
the game shades in view space, which changes no dot product.

What differs from the game, and why:

- The game reads a light mask from a full-screen target (slot 6); the material takes it as 1 (no shadow on the water).
- The constant buffer c1 is not in the frame dump (the dump lists c3 and up). It holds the refraction offset's limits
  and a horizon fog weight. The material uses ±0.05 and 1; they are guesses.
- The UV scrolls count the game's animation frames, taken as 30 a second. In the dump every layer stood at frame
  1199.6, so the tracks are read right, but the rate itself is not measured.
- The game's samplers filter trilinearly with no anisotropy and a LOD bias of −1; the material samples the same way.
  With Unreal's default anisotropic filtering the waves looked blotchy where the game's are fine horizontal streaks.
- The viewer's seabed is the collision's ground in flat sand colour, brighter than the game's textured seabed, so
  shallow water looks browner.

Checked against the game (replay of the shoreline run, angles A and B, mean colour over a band of open water 1,500 px
wide, 0–255):

| View | Viewer (R, G, B) | Game (R, G, B) | Spread, viewer / game |
| --- | --- | --- | --- |
| A, seq 2199 / f02325 | 142, 134, 160 | 110, 129, 141 | 35–40 / 23–25 |
| B, seq 2731 / f02912 | 146, 149, 160 | 125, 140, 147 | 23–30 / 26–31 |

Green matches within 9; red is 21 to 32 too high and blue 12 to 19, most of it where the flat sand shows through
shallow water. The game's tone curve was measured on the same dump to check that the two are comparable: its HDR
image (median 0.27) maps to the screen close to a plain sRGB encode with a shoulder above about 0.5, and the
viewer's default view (no post-processing) is an sRGB encode of the same linear values. The texture matches by eye:
fine ripples streaked along the horizon, and sparkles of the same size and spread. With the game's meshes in the
`.xsm`, the waterline test in flat colours still passes (11 pictures, worst offset 3.0 px).

## A background under the interface

Milestone 6, first piece: with `XCX_BRIDGE_BACKGROUND=pattern` (off by default, read once at the first present) the
game draws a test pattern where its 3D scene goes and its own interface over it, as it would over the scene. It shows
where a picture from elsewhere, such as the Unreal viewer's, would go, and which of the game's screens are drawn over
the scene and which in it. The preview shows the end result is possible; this piece shows where it fits in our renderer.

**Where.** The game brings its finished scene into the window image it presents with one draw: the frame's first
draw into that image, the FXAA and scaling pass or, at render scale 100, a plain copy
([vk_exec_draw.c](../runtime/vk_exec_draw.c), `vk_exec_scene_draw`, the draw `XCX_HIDE_UI` keeps). Everything the game
draws into the image after it is the interface. [vk_background.c](../runtime/vk_background.c) records the pattern in
place of that draw, in its pass and over its viewport, and skips the game's draw. A frame without that draw keeps the
game's own picture, and the log counts such frames every 600 presents.

**The pattern** ([bg_pattern.frag](../runtime/shaders/bg_pattern.frag)) has only pure colours, so it reaches the
window image exactly in any encoding: squares a ninth of the height in six colours, one white column that moves a
square every frame (a held picture shows), and the frame's number in black and white cells along the bottom.
[xcx_background_check.py](../tools/xcx_background_check.py) computes it again and says per screenshot what covers it:
nothing (`pattern`), the interface over part of it (`interface`), a fade over all of it (`faded`, with the factor), or
no pattern at all (`own picture`). `tests/xcx_background_test.py`, run in CI, checks the checker on made-up pictures and
the shader's colour table against it.

**The test** ([xcx_background.txt](../tools/input/plans/xcx_background.txt)) shoots the field with and without the
interface, the main menu, the battle palette and drawn weapons, a smaller window and back, each upscaler, and a map jump, with a
screenshot every half second besides. Runs of 21 December 2026, at 1920×1080:

| Path into the window image | Result |
| --- | --- |
| FXAA and scaling (render scale "game", upscaler FSR, then bilinear) | the pattern in every field frame (600 of 600 a report) |
| the plain copy at render scale 100 | the same |
| DLSS (render scale "game", the library from the installed game) | the same: with DLSS the scene still reaches the window image through that draw |

- With the interface hidden the picture is the pattern to the pixel (100 %): nothing of the scene is left anywhere.
- Over it, as over the scene: the field HUD, minimap, clock and area name, enemy level labels and their prompts,
  hints, the main menu with its panels and the darkening behind them, the battle palette, party list, enemy bar,
  damage numbers, item pick-ups and the translucent Battle Spoils window.
- Fades are drawn over the scene, under the interface: in the fade from the title and around a map jump the whole
  pattern is darkened by one factor (0.03 to 0.67 in the shots) while the HUD stays bright. So a background from
  elsewhere fades with the game.
- A smaller window (1280×720, live) gets the pattern at its own size, and back at 1920×1080.
- The only frames with the game's own picture are black ones: the loads ("Now Loading", which have no scene draw) and
  the fully black ends of fades, which look the same either way.

Not covered yet: HDR output (the shots read the window texture, which clips HDR; the pattern was not looked at on an
HDR display), FSR 4, the supersampled render scales, cutscenes and movies.

## A background from another process

Milestone 6, second piece: with `XCX_BRIDGE_BACKGROUND=share` the picture under the interface comes from another
process, through a shared-memory block the game makes at start. The test producer draws the same pattern as the first
piece. The Unreal viewer is to be the real producer (the third piece).

**The block** ([xcx_bridge_bg.h](../runtime/xcx_bridge_bg.h), named `Local\xcx-bridge-bg-<pid>` after the game's
process) has a header and two picture slots of up to 3840×2160 RGBA bytes each (66 MB, pagefile-backed: only the pages
a producer writes are touched). In the header the game writes the render frame it is at, the counter the bridge
samples carry as their frame (`XBR_OFF_FRAME`). A producer stamps each picture with the frame it drew it for and writes
it into the slot holding the older picture, under a sequence counter as in [the transport](#the-transport); the game
copies the newest whole picture out and drops a copy the producer changed meanwhile. Neither side waits for the other.

**When the game draws it** ([vk_background.c](../runtime/vk_background.c)): at its scene draw, the same place as the
pattern, when the newest picture is whole and at most `XCX_BRIDGE_BACKGROUND_LATE` frames older than the frame being
drawn (4 when not set). Otherwise, and before any picture arrives, the game draws its own scene in that frame. A
stalled, late or killed producer therefore gives the game's picture back within a few frames. A picture of another size is
stretched over the scene (nearest pixel). The game copies it each frame into a host-visible buffer of its own, which the
fragment shader ([bg_image.frag](../runtime/shaders/bg_image.frag)) reads. Every 600 frames the log counts the frames
that showed the picture and, for the others, why not (no picture, late, torn, bad size, no buffer free, no scene draw),
and it names the frame of each change.

**The producer** [xcx_bg_producer.py](../tools/xcx_bg_producer.py) finds the newest game's block and publishes one
picture each time the game moves on a frame. It can also misbehave: `--lag N` (stamps N frames behind),
`--stall-after S` (stops publishing, keeps the block), `--size WxH`. `tests/xcx_bridge_bg_test.py`, run in CI, checks the
block without the game: a fast producer against a slow reader keeps no torn picture (while copies without the counter's
check do tear), the slots' order, a producer that died mid-write, the refusals, and a picture handed from the Python
producer to the C side in another process.

**The live run** ([xcx_background_share.txt](../tools/input/plans/xcx_background_share.txt), 21 December 2026, 1920×1080):
the game in the field and its main menu, with producers started one after another beside it (each a separate run of the
producer; the frames are the game's log):

| Producer | The game |
| --- | --- |
| none yet (loading, title, the first seconds in the field) | its own scene |
| fresh, 25 s | the picture from frame 1757, under the HUD and the main menu; 0.01 frames old on average |
| stalls after 4 s | the picture, then its own scene from frame 3331, 3.7 s in |
| stamps 8 frames late | its own scene throughout |
| 960×540 | the picture, stretched (the screenshots match the pattern pixel for pixel) |
| fresh, killed after 6 s | the picture, then its own scene from frame 5048 |
| a new one | the picture again from frame 5406, until it ended |

No copy was torn and no frame lacked a free buffer. Between two producers the game showed its own scene for the 26 to
32 frames the next one took to start. The screenshot series agrees with the log at every change, and the game's
screenshots without the picture show its real field scene under the HUD. The Python producer takes 3 to 17 ms a
picture at 1920×1080. The game's mean frame rate in the minute spent mostly on the shared picture was 54.7 fps, against
53.6 in a run with the pattern, measured over whole minutes with loads in them, not as a comparison of the two
alone. In the main menu's gear screen, which shows a character preview, there is no scene draw: the game keeps its own
picture there.

Not covered yet: a producer on another machine (the block is local), HDR output (the shader writes the bytes as SDR),
and the cost of the per-frame copy at 4K.

## Unreal's frame under the game's interface

Milestone 6, third piece: with `-XcxToGame` the viewer writes each frame of its window into the game's background
block, and a game started with `XCX_BRIDGE_SHARE=1 XCX_BRIDGE_BACKGROUND=share` draws it in place of its own 3D scene,
under its own interface.

**How** ([XcxBackgroundOut.h](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Public/XcxBackgroundOut.h)): each tick
the viewer tells its render thread the frame stamp of the sample whose camera it is drawing (the sample's
`XBR_OFF_FRAME`, the game's own counter). At each present of the window (Slate's `OnBackBufferReadyToPresent`) the
back buffer is copied into a GPU readback buffer; the viewer waits for its own GPU to finish the copy, converts it to
RGBA bytes and writes it into the block with that stamp ([The background's lag](#the-backgrounds-lag) has why and
`-XcxToGameNoWait`, which does not wait). The viewer writes only while it is live with a camera and the field loaded, so a stale or loading viewer, or one that
quits, gives the game its own picture back within the age limit. Its status text is off then (`-XcxText` keeps it),
since it would be drawn under the game's interface. `tests/xcx_viewer_test.py` checks the writer's sizes and offsets
against [xcx_bridge_bg.h](../runtime/xcx_bridge_bg.h).

~~~powershell
python tools/run_game.py <build> --plan tools/input/plans/xcx_viewer_live.txt --fast-title --env XCX_BRIDGE_SHARE=1 --env XCX_BRIDGE_BACKGROUND=share --env XCX_AUDIO=none --env XCX_VOLUME=0
python tools/xcx_viewer.py run -XcxToGame          # once the game is in the field
~~~

**Live, beside the game** (21 December 2026, both at 1920×1080, the viewer capped at 60 frames a second;
[xcx_viewer_live.txt](../tools/input/plans/xcx_viewer_live.txt): standing, a camera turn, a run while turning, the main
menu):

- In the game's screenshots the viewer's frame fills the scene, with the game's own interface over it: clock, area
  name, minimap, the enemy's level label and the prompt bar.
- Age: the viewer wrote each frame 2.0 game frames after the game drew the camera it shows (3 to 5 at most). In the
  first run, with the limit raised to 30 to see the whole spread, the game drew it 2.1 frames old on average and 5 at
  most, through the stand, the turn, the run and the main menu (the picture in 600 of 600 frames in each report). In
  a third, at the default limit of 4, through the same plan: 2.0 to 2.1 frames on average, 3 at most, no frame late,
  the picture in 600 of 600 frames in every report. So the background trails the game's own interface by about two
  game frames (33 ms at 60 fps):
  standing still that is nothing; while the camera turns it is two frames of camera motion (milestone 3 measured a
  median 1.3 px a frame and about 30 px at the 95th percentile while turning).
- Readbacks: none had to be skipped for want of a free buffer; one or two copies a run were dropped for a newer one.
- In the second run the viewer quit after 60 s: the game drew its own scene again from the next frame past the limit, and the screenshots show
  the field. Before the viewer had sent anything (the 40 s Unreal took to start) it drew its own scene too.
- The game's frame rate with the viewer writing to it: 53.1 to 54.9 fps over whole minutes, as in the runs without it
  (53.6 and 54.7).

Not covered yet: a viewer window of another size or aspect (the game stretches it), HDR, and the viewer drawing the
game's world rather than markers; the shoreline sample (`-XcxSample`) draws one place of it. The lag is in the next
section.

### The background's lag

The runs above showed Unreal's picture about two game frames behind the game's own interface. The cause, and what
now makes up for it:

**Where the frames went** (the viewer's `-XcxToGameLog=<file.csv>` gives the game's frame at each stage of every
picture; [xcx_background_lag.py](../tools/xcx_background_lag.py) `--stages` reads it):

| Stage | Game frames after the camera's frame, median (p95) |
| --- | --- |
| The viewer's render thread takes the stamp | 1 (1) |
| The back buffer is copied | 1 (2) |
| The copy is written into the block, at the next present | 2 (3) |
| The game draws it (its per-frame log, `XCX_BRIDGE_BACKGROUND_LOG`) | 2 (3), 2.3 on average |

The first frame is inherent: the game publishes frame N's camera once it has drawn N, so it is at N + 1 before
Unreal can start. The readback finished a present later only because the viewer did not wait for it.

**What was tried, measured offline first** (`xcx_background_lag.py --simulate 1,2,3` replays the game's bridge
recording as if each picture were shown 1 to 3 frames late, and scores every way of making up for it on the four
landmarks; one run of the live plan, 1080p, median (p95), at two frames late):

| | Turning in place | Running and turning |
| --- | --- | --- |
| The picture as drawn | 36 (59) px | 18 (107) px |
| Turned by the camera's turn in the game (rotation-only warp, as VR timewarp) | 104 (165) px | 58 (135) px |
| Warped through a plane at the leader's distance | 15 (45) px | 53 (92) px |
| The viewer's camera moved ahead along its motion | 1.6 (16) px | 1.3 (16) px |

The game's camera orbits the leader: when it turns it also swings around them, so the scene near the leader hardly
moves on screen while the view direction does. A rotation-only warp moves everything by the full turn and makes it
three times worse; it was built and run live once (108 px median error), then taken out. A plane at the leader's
distance fixes the orbit while turning in place but not while the leader runs. Moving the camera ahead along its
motion is right for orbit and travel alike, since it moves the whole camera, and it overshoots only where the motion
changes within the frames it guesses across.

**What the viewer does now** ([XcxViewerActor.cpp](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Private/XcxViewerActor.cpp)
`SetCamera`, [XcxBackgroundOut.h](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Public/XcxBackgroundOut.h)):

- It waits for its own readback in the present that made it and writes the picture then, a frame sooner. The game
  still never waits: it draws whatever whole picture the block holds.
- The game writes the stamp of each picture it draws and the frame it draws it in back into the block's header
  (offsets 64 and 72, [xcx_bridge_bg.h](../runtime/xcx_bridge_bg.h)). The viewer averages how late its pictures are
  shown over about a second and moves its camera that many frames further along the motion between the last two
  cameras it received: the same turn and the same travel per frame. Not across a scene change, a gap of more than four
  frames or a jump of more than 3 m a frame. Each picture says how far ahead it was drawn (slot offset 40), and the
  game's report gives the average. `-XcxPredict=<frames>` sets the distance by hand (`0`: off).

**Live, beside the game** (21 December 2026, the live plan as above, 1080p, screenshots every 0.2 s; the landmarks
found in the game's screenshots against the game's own camera of that frame, so what the player saw):

| | Shown late | Still | Turning | Running and turning |
| --- | --- | --- | --- | --- |
| Before (`-XcxPredict=0 -XcxToGameNoWait`) | 2.3 frames on average, 4 at most | 0.60 (0.70) px | 47 (95) px | 67 (130) px |
| Now | 1.15 frames on average, 2 at most; moved 1.15 ahead | 0.55 (0.57) px | 2.3 (14) px | 7.8 (46) px |

Median (p95), over 744 to 812 still landmarks and 34 to 84 moving ones a row. The rest of the error while running is
the leader's uneven stride: the recording shows the camera moving 0.21 and 0.31 m on alternate frames, which a
straight continuation of the last step cannot follow, and the picture is sometimes shown one frame later than the
average it was aimed at. A screenshot named `f<N>` shows the picture of frame N − 1 as the background counts frames
(its landmarks fall within 0.64 px of that picture's camera and nowhere near N's), and the tool reads it so.

The game's frame rate is the same either way: in two runs of the plan without screenshots or recording, 57.9 and
60.0 fps over its two minutes before, 58.3 and 60.0 after (the first minute includes the load; the screenshots of
the runs above cost some 10 fps in both). At a steady 60 the pictures were shown 2.6 frames late before and 1.0 to 1.1
after, 2 at most.

Not done: an opt-in wait in the game for the picture of its own frame (the brief's last resort). With the picture
1.15 frames late and moved ahead, what is left is a few pixels while turning; a wait would hold the game's present
for a frame of Unreal's work and was not built. Not measured: the viewer's own frame rate while it waits for its
readback (it is capped at 60 and kept up: no frame was left uncopied), and other camera motion than the plan's
(the camera snapping behind the leader, cutscenes).

```powershell
python tools/xcx_background_lag.py --recording <run>\rec\<file>.xbr --frames <run>\frames.csv --viewer-log XcxViewer.log --stages stages.csv --shots <shots folder>
python tools/xcx_background_lag.py --recording <run>\rec\<file>.xbr --viewer-log XcxViewer.log --simulate 1,2,3
```

## The game's world in the viewer

Milestone 7: the viewer draws the game's own world (terrain, placed models, the sea and the sky) in place of markers
and the one collision sample, converted from the user's game files. Everything converted stays in the host project's
`GameData` folder on D: or under `build/`; only the tools and the plugin code are in the repository.

**What the game's world map holds** (the xc3_gltf export of `map/ma9990.wismhd`, base levels of detail only, as
xc3_model loads them: `map_models_group_legacy` and `props_group_legacy` in `xc3_model/src/map/legacy.rs`, with our
patch for placement chunks below):

| Part | In the export | Meshes | Placed |
| --- | --- | --- | --- |
| Terrain and fixed map models (`group0`) | world coordinates, one node per mesh | 18,764 | once each |
| Props: rocks, trees, buildings (`group1`) | a node per placement, with its transform | 10,360 | 955,179 times (519,853 without the patch) |
| The sea and the sky | the environment model, which xc3_model skips for XCX ([How the game draws the sea](#how-the-game-draws-the-sea)) | 2 + 11 | once |

**Placement chunks.** The game places most props in two ways: a prop group's own instance list, and placement chunks,
168 separate blocks of the map data (header words 27 and 28 of `ma9990.wismhd`, our `placement` table in
[map-mods.md](map-mods.md)) holding 322,643 placements in all. A prop group lists the chunks it draws (words 14 and 15
of its decompressed block: offset and count of 32-byte links, the chunk's index first), and a chunk's placements name
that group's levels of detail as its own instances do. xc3_model reads the chunks (`prop_positions`) but never applies
them (`load_prop_model_group_legacy_inner` takes them as an unused argument). At the beach every rock is placed this
way: without them the export has sand and sea there and no rock within 300 m. Our patch,
[tools/xc3_lib/placements.patch](../tools/xc3_lib/placements.patch) against xc3_lib 0cf41b7, keeps each group's links
and adds the linked chunks' placements to its instances; it also skips an out-of-range index instead of panicking.
Build xc3_gltf from a patched copy outside the repository:

```
git -C refs/xc3_lib archive HEAD | tar -x -C <dir>
git apply <repo>/tools/xc3_lib/placements.patch         (in <dir>)
cargo build --release -p xc3_gltf                       (in <dir>)
xc3_gltf map/ma9990.wismhd -o <GameData>/export2/ma9990.gltf
```

The export takes 14 s and 3.5 GB (export2 beside the first export on D:).

The terrain's meshes are tiles of one to two kilometres. A prop's mesh is drawn hundreds of times on average, so props
must be drawn as instances. The export's bounds of a prop mesh are the whole vertex buffer's, not the mesh's: the
converter measures each mesh's own vertices.

**The pieces**, each tried on its own:

1. **The beach area, loaded at run time.** [xcx_world.py](../tools/xcx_world.py) `area` cuts a radius around a point
   out of the export: terrain triangles in it and the props placed in it, each prop mesh once with its placements, and
   the materials with their base colour textures. It writes one area file (`.xwa`) in `GameData`. The viewer loads it
   with `-XcxWorld=<file>`: a static mesh built at run time per mesh, one instanced component (HISM) per prop mesh with
   its placements, and a material per game material from one base material made in code (base colour texture times
   its factor, as xc3_gltf assigns it). `-XcxWorldFlat` draws it unlit in the milestone 4 colours instead (sand,
   rock grey, sea), so `xcx_shoreline.py measure` measures it as it measured the collision. Test: the milestone 4
   plan at the beach, two angles, three loads: waterline, rock edges and foot contact in pixels against the game's
   frames, plus load time and the viewer's frame rate. **Done**, results below.
2. **Streaming.** The world cut into square cells (about 500 m) once; the viewer keeps the cells around the camera the
   bridge sample reports loaded and drops the far ones. Test: a run across several cells with load times, frame rate
   and memory, and the measure at a second place. **Done**, results below.
3. **The sky and closer materials.** The environment model's 11 sky meshes (clouds, sun, planet) at the camera, and
   materials nearer the game's shaders: terrain layers blended as the game blends them (its names pair layers, such as
   `ma02a_Cliff02_ma02a_Lawn01`), normal maps, alpha-tested foliage. Test: mean colour and edges against the game's
   frames at the same places; the shader work is measured, not by eye.
4. **A whole region, then the world.** Size and time on disk, load times, frame rate. The whole export is 3.3 GB of
   glTF and textures; at this step the open question is whether the cells stay files loaded at run time or become
   cooked Unreal assets (Nanite, compressed textures, World Partition). That choice is costly to undo once thousands of
   assets are imported, so it is put to the user with the numbers from pieces 1 to 3.

Characters, animation, lighting and the time of day are left for later.

### Piece 1: an area loaded at run time

```
python tools/xcx_world.py area --gltf <GameData>/export2/ma9990.gltf --at=-1230,4500 --radius 300 --out <GameData>/world/beach300.xwa
python tools/xcx_viewer.py run -XcxWorld=<GameData>/world/beach300.xwa -XcxWorldFlat -XcxSample=<GameData>/shoreline/beach.xsm ...
python tools/xcx_viewer.py run -XcxWorld=<GameData>/world/beach2k.xwa -XcxSample=<GameData>/shoreline/beach_sea.xsm -XcxSea=<GameData>/sea ...
```

(`--at=` with the equals sign: the value starts with a minus.) With a world loaded, the sample gives only its sea: its
ground and rock parts are left out, so the world's drawn terrain and rocks take their place. The format of the area
file is in the docstring of [xcx_world.py](../tools/xcx_world.py); the viewer's loader is
[XcxWorld.cpp](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Private/XcxWorld.cpp) `XcxWorld::Load`. Two things
in it were found by running it:

- Triangles keep glTF's corner order. The change into Unreal's space is a mirror, which turns glTF's counter-clockwise
  front faces into the clockwise ones Unreal draws; with the corners swapped the ground was culled and only the sea
  showed.
- The base material sets its instanced-mesh usage with `UMaterial::SetUsageByFlag`. `SetMaterialUsage` refuses
  outside the editor proper (the viewer runs as `UnrealEditor -game`), and the props then drew in the engine's default
  grey material.

**Results** (the milestone 4 shoreline plan, [xcx_shoreline.txt](../tools/input/plans/xcx_shoreline.txt), the game
and the viewer live side by side, 1920x1080):

| | 300 m, flat | 2 km, textured |
| --- | --- | --- |
| Area file | 0.1 MB, cut in 9 s | 15.6 MB, cut in 9 s |
| Meshes, placements, triangles | 13, 108, 1,617 | 2,014, 85,836, 275,935 |
| Materials, textures | 8, flat | 448, 95 (2,720 PNG files in the export) |
| Built at start | 0.01 s | 2.3 to 2.9 s |
| Viewer frame time, median | 16.7 ms | 16.7 ms (p99 133 ms, while the viewer takes its screenshots) |

The 300 m area measured with `xcx_shoreline.py measure` against the game's frames, 8 views over three loads:

| | Waterline | Rock bottoms | Rock tops | Feet |
| --- | --- | --- | --- | --- |
| Drawn world (this piece) | 0 px in every view (246 to 1,141 columns) | 0 to 1 px, one −3 | −1.5 to +3, one +7 | 4 mm below, 1.0 to 1.1 px |
| Collision (milestone 4) | 0 px | −1 to +3 px | up to +7 px | the same |

The one failure of the check, a rock bottom off by 7.5 px in one view, is the player's Skell: the map jump set it down
in front of that rock in the game's frame (the gotcha the plan's short warp avoids elsewhere), and the measure
compared the Skell's edge with the rock's. Rock tops are mostly within 3 px now, where the collision's hulls stood
up to 7 px above the drawn rocks; the one +7 is a rock cut by the picture's edge (28 columns).

The textured run has the terrain's base textures, the rocks', and the cliffs' as xc3_gltf assigns them. Not yet as
the game: foliage is drawn opaque (its alpha is not cut out, so bushes are solid blocks), terrain layers are not
blended (each triangle shows one layer's texture), there is no sky (black) and no lighting (unlit). Those are piece 3.

The slow frames at the 99th percentile are the viewer's own screenshots, not the game's loads. In the three textured
runs, 226 of the 230 viewer frames over 33 ms fall on a frame where `-XcxShots` read the picture back. The game's
interval between published frames is as long at those moments: the readback holds the GPU the two programs share.
Piece 2's frame-rate run, without screenshots, confirms it.

### Piece 2: streaming in cells

```
python tools/xcx_world.py cells --gltf <GameData>/export2/ma9990.gltf --out <GameData>/world/cells
python tools/xcx_viewer.py run -XcxWorldCells=<GameData>/world/cells [-XcxWorldRadius=1500] [-XcxWorldBudget=4]
    [-XcxWorldLog=<file.csv>] [-XcxWorldFlat] -XcxSample=... ...
```

`cells` cuts the whole map once into square cells of 500 m. Each terrain or batch triangle goes to the cell under its
centre and each placed prop to the cell under its origin. A prop mesh is stored once for every cell that places it.
The world folder holds three files: `world.xww` (materials, prop mesh table, cell table), `props.bin` and `cells.bin`.
Their format is in the docstring of [xcx_world.py](../tools/xcx_world.py).

The viewer's streamer is [XcxWorld.cpp](../unreal/XcxBridgeViewer/Source/XcxBridgeViewer/Private/XcxWorld.cpp)
`XcxWorld::FStream`. Each tick it takes the camera's position from the bridge and works on the game thread within a
budget:

- It asks for the cells within the radius (1.5 km), nearest first, up to eight at once.
- A pool thread reads a cell's meshes and placements, and the prop meshes and textures no earlier cell claimed.
- The game thread builds what was read, in steps: a texture, a prop mesh, a cell's mesh, and then one instanced
  component per prop mesh. It builds the nearest cells first.
- A cell past the radius plus one cell is dropped, the farthest first and one a tick. Prop meshes and textures stay
  for the cells that come later.

Four things in it were found by running it:

| Found | Change |
| --- | --- |
| A cell's terrain built as one mesh (up to 8 MB) held a frame for 85 ms | `cells` cuts a cell's terrain and batches into meshes of at most 4,096 triangles (about 10 ms each) |
| Placing all of a cell's props in one step took up to 60 ms | one instanced component a step |
| After a map jump about thirty cells are dropped at once: up to 111 ms in one tick | one drop a tick, the farthest first |
| Cells came in the order they were read: the view at the arrival point waited for cells far away, 3.3 s at the median | the nearest built first; while a cell within 300 m is not drawn yet, the budget is 30 ms instead of 4 |

The whole map cuts into 566 cells in 18 s: 474 MB, the largest cell 8.1 MB, 5,671,296 terrain and batch triangles,
11,398 prop meshes placed 945,248 times, 9,261 materials.

**Results.** The plan [xcx_world_cells.txt](../tools/input/plans/xcx_world_cells.txt) visits these places:

1. the beach;
2. 2 km south along the coast, in warps of about 500 m;
3. a second shoreline 1 km north of the beach, from two angles;
4. a map jump of 2.4 km north-west;
5. back to the beach.

The game and the viewer ran live side by side at 1920x1080.

The cell log of the flat run with screenshots:

| | |
| --- | --- |
| Cells loaded, dropped, most at once | 146, 104, 52 |
| Prop meshes built | 5,739 |
| Time from a cell being asked for to being drawn | 0.7 s at the median, 3.7 s at the 90th percentile, 8.0 s at most (after the 2.4 km jump) |
| Build tick (budget 4 ms) | 4.6 ms at the median, 30 ms at the 99th percentile, 36.5 ms at most |
| Slowest step | a prop mesh 20 ms, a cell's mesh 11 ms, a component 2 ms, a drop 35 ms (1.4 ms at the median) |
| Memory in use | 1.9 GB before the first cell, 3.9 GB at most |

The textured run, without screenshots, measures frame rate and memory:

| | |
| --- | --- |
| Textures made | 363 |
| Time from asked to drawn | 0.6 s at the median, 3.9 s at the 90th percentile, 8.3 s at most |
| Build tick | 4.5 ms at the median, 31 ms at the 99th percentile, 42 ms at most |
| Viewer frame time | 16.7 ms at the median, 21.8 ms at the 99th percentile; 20 of 5,795 frames over 33 ms, 4 over 50 ms |
| Memory in use | 1.9 GB before the first cell, 4.6 GB at most |

The two longest frames, 88 and 108 ms, fall while the game is loading after a map jump. The game publishes frame 0
then, and its own interval between frames is as long. Without screenshots the 99th percentile is 21.8 ms, against
133 ms in piece 1's textured runs, which took them.

The shoreline measure at the beach and at the second shoreline, flat colours:

| View | Waterline | Rock bottoms | Rock tops | Feet |
| --- | --- | --- | --- | --- |
| The beach, arriving | 0 px (1,393 columns) | 0, 0, 0 px | +1, +1.5 | 4 mm below, 1.0 px |
| Second shoreline, north-east | −1 px (609 columns) | 0, −3, −3 px | 0, +5, −8.5 | 1.0 px |
| Second shoreline, south-east | none found: surf over the foreground | 0, 0, −1 px | +2, −1, +4.5 | 1.0 px |
| The beach, back again | −1 px (1,389 columns) | +1, 0, 0 px | +1, +4, −4 | 1.0 px |

In the north-east view, the two −3 px bottoms are a cliff on the far shore (93 columns) and a small rock standing in
the water (10 columns), whose foot is under the game's translucent sea. On the warps south along the coast the view
is a cliff face, with nothing to measure. In the far view after the jump, the party's Skells stand in front of the
camera in the game's frame, so that view is not measured. The check's overall result, 6 px, comes from that view.

The measure was changed twice to read these pictures:

- A patch of rock cut by the picture's top edge is skipped. It is overhead, such as the arch's underside or a tree's
  crown, where the patch's lower edge is a prop meeting the terrain it belongs to. In the game's picture it is the
  same rock, with no edge there.
- Columns under the game's minimap are skipped.

The waits after the long map jumps went from 2 s to 5 s. With 2 s the plan's short warp came before the game set the
Skell down, so the Skell stood in front of the view.

What is still missing: the rocks of the far views pop in as their cells arrive. Nothing stands in for a cell that is
not drawn yet, such as a coarse level of detail for the whole map. That belongs with piece 4's choice of format.

## Milestones and independent tests

Each row is a milestone: a set of commits on its own branch, tested on its own and merged locally before the next one
starts. Keep the experiment off by default.

| Milestone | Change | How to test it before the next change |
| --- | --- | --- |
| 1 | Record camera and leader samples with their source IDs on 2.0.0 ([The recording](#the-recording)). | Compare against world-probe logs while stationary, running, turning and fast travelling. Verify no recording when disabled, no stale scene after load and safe refusal on unsupported builds. |
| 2 | Add the local snapshot transport and a console reader ([The transport](#the-transport)). | Replay synthetic samples. Stall, disconnect and restart the reader. Check for torn reads, invalid versions and blocked game frames. |
| 3 | Add the Unreal grid, camera and capsule viewer ([The viewer](#the-viewer)). | Replay a synthetic axis test that includes a left/right landmark pair, so a mirrored basis shows at once, then compare live views. Aim for at most two pixels of static landmark error at 1080p. Measure moving error separately. |
| 4 | Convert and place one local shoreline sample ([The shoreline sample](#the-shoreline-sample)). | Compare three landmarks, the waterline and player foot contact at two camera angles. Reload the area twice. |
| 5 | Track one enemy as a proxy ([The enemy](#the-enemy); the sphere in [The viewer](#the-viewer)). | Follow its marker through combat, despawn and a return visit. Check that a reused handle never revives the old proxy. |
| 6 | Test a replacement background beneath XCX's UI ([A background under the interface](#a-background-under-the-interface), [from another process](#a-background-from-another-process), [Unreal's frame](#unreals-frame-under-the-games-interface)). | Use a generated test pattern. Verify menus, fades, resizing and immediate fallback with no viewer connected. |

After these tests, decide separately whether to pursue full actor animation, world
streaming and GPU image sharing. The first useful deliverable is a recording that
shows whether the XCX camera and leader can be matched reliably. It needs no Unreal
installation and remains useful for diagnosing co-op movement even if the renderer
experiment stops there.
