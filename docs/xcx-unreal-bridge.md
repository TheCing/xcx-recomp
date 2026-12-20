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
   `build/xcx-bridge/` so a test can replay it without running the game. Then use a
   Windows shared-memory mapping per XCX process. One writer and one reader need no
   slot ownership: a sequence counter around a single snapshot is enough. The writer
   makes the counter odd, writes, then makes it even. The reader copies the snapshot
   and keeps the copy only if the counter was even and unchanged on both sides of the
   copy; otherwise it retries or keeps its previous frame. A triple buffer works too
   if copies grow large. XCX must never wait for Unreal.
4. **Draw the snapshot.** A proposed Unreal C++ component reads a local copy on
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
(`xc3_lib/src/mxmd/legacy.rs` and `msrd.rs`). Whether xc3_lib also covers XCX's map
placements and terrain has not been checked. Copied code keeps its header and gets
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

The first piece exists: [xcx_bridge_record.c](../runtime/xcx_bridge_record.c) writes one sample per game update while
`XCX_BRIDGE_RECORD` names a folder, and [xcx_bridge_read.py](../tools/xcx_bridge_read.py) reads it. Off by default:
unset (or `0`), the update hook and each GPU submission test one global, the scene camera is not asked for and no
file is made. XCX DE 2.0.0 only, the one build with the update hook and the leader and zone reads; another build logs
that it records nothing.

~~~powershell
$env:XCX_BRIDGE_RECORD = "C:\xcx-recomp\build\xcx-bridge"   # an absolute path: the game runs in its own folder
~~~

Each run writes `xbr-<date>-<time>-<pid>.xbr`, a plain sequence of 232-byte samples. The field table, offsets and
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

## Proposed pull requests and independent tests

Each row is a separate proposal. Agree on the order in Discussion and open the
first piece before building the next. Keep the experiment off by default.

| Order | Change | How to test it before the next change |
| --- | --- | --- |
| 1 | Record camera and leader samples with their source IDs on 2.0.0 ([The recording](#the-recording)). | Compare against world-probe logs while stationary, running, turning and fast travelling. Verify no recording when disabled, no stale scene after load and safe refusal on unsupported builds. |
| 2 | Add the local snapshot transport and a console reader. | Replay synthetic samples. Stall, disconnect and restart the reader. Check for torn reads, invalid versions and blocked game frames. |
| 3 | Add the Unreal grid, camera and capsule viewer. | Replay a synthetic axis test that includes a left/right landmark pair, so a mirrored basis shows at once, then compare live views. Aim for at most two pixels of static landmark error at 1080p. Measure moving error separately. |
| 4 | Convert and place one local shoreline sample. | Compare three landmarks, the waterline and player foot contact at two camera angles. Reload the area twice. |
| 5 | Track one enemy as a proxy. | Follow its marker through combat, despawn and a return visit. Check that a reused handle never revives the old proxy. |
| 6 | Test a replacement background beneath XCX's UI. | Use a generated test pattern. Verify menus, fades, resizing and immediate fallback with no viewer connected. |

After these tests, decide separately whether to pursue full actor animation, world
streaming and GPU image sharing. The first useful deliverable is a recording that
shows whether the XCX camera and leader can be matched reliably. It needs no Unreal
installation and remains useful for diagnosing co-op movement even if the renderer
experiment stops there.
