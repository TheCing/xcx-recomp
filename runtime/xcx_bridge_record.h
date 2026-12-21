// The bridge recorder: the scene camera and the party leader, sampled together and tagged with their sources, written
// to a file for a viewer outside the game to replay (xcx_bridge_record.c, docs/xcx-unreal-bridge.md, "The
// recording"), and shared live (xcx_bridge_share.h, "The transport"). Off unless XCX_BRIDGE_RECORD names a folder or
// XCX_BRIDGE_SHARE is 1; XCX DE 2.0.0 only.
#pragma once
#include <stdint.h>

void xcx_bridge_record_start(void);   // boot: reads XCX_BRIDGE_RECORD, XCX_BRIDGE_SHARE; off without
// The game's frame update hook (dev_warp.c rt_dev_warp_frame), game thread, at the update's entry.
void xcx_bridge_frame(void);
// The count of game updates since recording started (the ID of the current one); 0 while the recorder is off. Any
// thread: vk_backend tags each GPU submission with it (scene_camera_submit_update).
uint64_t xcx_bridge_update_id(void);
// render_lists.c, 2.0.0: the render job starts recording into command list slot `slot`, and the flip hands slot
// `slot` to the render thread's replay. Together they say which game update recorded the lists a submission replays.
void xcx_bridge_render_job(int slot);
void xcx_bridge_render_flip(int slot);
// The update of the render job whose lists the render thread replays now (0: none known, or the recorder off).
uint64_t xcx_bridge_job_id(void);
