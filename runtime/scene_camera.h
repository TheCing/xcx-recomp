// The scene camera (scene_camera.c): the view and projection the game draws the scene with: the last frame's for the
// world probe's test lines, the current frame's for Target lines (vk_lines.c).
#pragma once
#include <stdint.h>

// Set while something wants the camera; vk_exec_draw feeds scene_camera_note_draw while it is. Each draw that binds a
// 0x300-byte block then costs a scan of this frame's few candidate blocks and the ones turned down (scene_camera.c).
extern int scene_camera_on;
void scene_camera_want(void);         // any thread: from now until the game closes (the world probe's test lines)
void scene_camera_want_now(void);     // any thread, each frame it is needed; lapses a second after the last call
// vk_exec_draw, render thread: a draw's vertex c3 binding (address and size) in render frame `frame`, and the viewport
// it draws with (x, y, width, height, before any upscaler jitter) into a target of tw x th pixels
void scene_camera_note_draw(uint64_t addr, uint64_t size, uint64_t frame, const float vp[4], uint32_t tw, uint32_t th);
// vk_backend, the thread that replays a GPU submission, before it: the game update it was queued in
// (xcx_bridge_update_id) and the one whose render job recorded its command lists (xcx_bridge_job_id); 0 while the
// bridge recorder is off. The camera found in its draws carries them.
void scene_camera_submit_update(uint64_t update, uint64_t job);
// The camera of the last frame drawn: view rows 0-2 (world to view, 3x4) then projection rows 0-2 (row-major; the
// projection's row 3 is (0, 0, -1, 0)), and the render frame it belongs to. 0 before the first frame after the want.
int scene_camera_get(float m[24], uint64_t *frame);
int scene_camera_now(float m[24]);    // render thread, after the scene's draws: this frame's camera, as scene_camera_get
// Where the camera of the last frame drawn came from (scene_camera_get_source): its render frame, the game updates of
// its submission (scene_camera_submit_update), and the viewport and target size of the first scene draw that used it.
typedef struct { uint64_t frame, update, job; float viewport[4]; uint32_t target[2]; } SceneCameraSource;
int scene_camera_get_source(float m[24], SceneCameraSource *src);   // as scene_camera_get
