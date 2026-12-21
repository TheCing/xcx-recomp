// XCX_BRIDGE_BACKGROUND: a picture in place of the game's 3D scene, under its interface (milestone 6 of
// docs/xcx-unreal-bridge.md, "A background under the interface" and "A background from another process").
//   pattern  a test pattern drawn here: where a picture from elsewhere (an Unreal viewer's) goes, and which of the
//            game's screens are drawn over the scene and which in it
//   share    the newest picture another process put in the background block (xcx_bridge_bg.h), while it is at most
//            XCX_BRIDGE_BACKGROUND_LATE frames old (4 when not set); else, and while there is none, the game's own scene.
//            Each picture drawn goes back into the block's header (xbg_set_shown), so the producer knows how late its
//            pictures arrive and can aim its camera that far ahead. XCX_BRIDGE_BACKGROUND_LOG=<file> writes a line a
//            frame: the frame, what it showed, the picture's stamp and the frames its camera was moved ahead by.
//
// Where: the game brings its finished scene into the window image it presents with one draw, the frame's first draw
// into that image (vk_exec_draw.c vk_exec_scene_draw: the FXAA and scaling pass, or the plain copy at render scale
// 100). Everything drawn into the image after it is the interface. This file records the pattern in place of that draw,
// in its pass and over its viewport, and the game's draw is skipped; the interface then draws over the pattern as it
// would over the scene. A frame without that draw (a load; a movie) keeps its own picture, and the log counts such
// frames. With DLSS too the scene reaches the window image through that draw (measured at 1920x1080, 2026-12-21).
//
// The pattern (runtime/shaders/bg_pattern.frag) is pure colours with the frame's number along the bottom, so
// tools/xcx_background_check.py can tell pattern from interface pixel by pixel in the game's screenshots. A shared
// picture is copied each frame from the block into a host-visible buffer of our own, which the fragment shader
// (runtime/shaders/bg_image.frag) reads; four such buffers, each free again once the GPU finished the frame using it.
//
// Read once, at the first present, as a test setting; off: one test a draw and one a present.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bg_image_spv.h"
#include "bg_pattern_spv.h"
#include "hdr_fullscreen_spv.h"
#include "host.h"
#include "nvn_api.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_exec.h"
#include "xcx_bridge_bg.h"

int vk_background_on;   // the setting: vk_exec_draw.c asks vk_background_draw only then

enum { PATTERN = 1, SHARE = 2 };
// What a frame showed: the picture (or the pattern), or the game's own scene and why. NOSCENE: no scene draw into the
// window image (a load, a movie).
enum { SHOWN, NOSCENE, NONE, LATE, TORN, BAD, BUSY, OUTCOMES };
static const char *const outcome_name[OUTCOMES] = {"shown", "no scene draw", "no picture", "late", "torn",
                                                   "bad size", "no buffer free"};
enum { RING = 4, CHANGES = 400 };

// The thread that prepares the draws keeps all of this; the presents run on it too, in order (vk_backend.c).
enum { WINDOWS = 4, REPORT = 600 };
typedef struct { VkPipeline pipe; VkFormat color, depth, stencil; } Pipe;   // for the pass formats it was made for
static struct {
    int mode;
    struct { VkImage image; uint64_t frame; } win[WINDOWS];   // the images presented last
    uint64_t frame;                                           // presents so far
    int first;                                                // the frame's first draw into a window image is to come
    int outcome, last_outcome;                                // this frame's (NOSCENE until the scene draw), the last
    uint32_t count[OUTCOMES];                                 // frames since the last report, by outcome
    uint64_t age_sum, age_max;                                // ... the shown pictures' ages, in frames
    uint32_t changes;                                         // outcome changes logged
    VkPipelineLayout layout, ilayout;                         // the pattern's; the picture's (with its buffer)
    VkDescriptorSetLayout dsl;
    PFN_vkCmdPushDescriptorSetKHR push;
    Pipe pp[2];                                               // the pattern's, the picture's
    int failed;                                               // no pipeline: off for good
    // share
    XbgBlock blk;
    uint32_t late;                                            // the oldest picture shown, in frames
    struct { VkBuffer buf; VmaAllocation alloc; uint8_t *map; uint64_t size; int busy; } ring[RING];
    XbgPicture pic;                                           // the last shown
    uint32_t producer;                                        // its producer, for the log
    uint64_t stamp_shown, now_shown;                          // this frame's picture's stamp, and the frame it was shown in
    uint32_t ahead_shown;                                     // ... and the frames its camera was moved ahead (1/1000)
    uint64_t ahead_sum;                                       // the report's sum of those
    FILE *log;                                                // XCX_BRIDGE_BACKGROUND_LOG
} B;

typedef struct { float origin[2], size[2]; uint32_t frame; } BgPush;
typedef struct { float origin[2], size[2]; uint32_t src[2], srgb; } ImgPush;

static void close_block(void) {
    xbg_close(&B.blk);
    if (B.log) fflush(B.log);   // the frames since the last report's flush
}

static void start(void) {
    char v[16];
    if (!plat_getenv("XCX_BRIDGE_BACKGROUND", v, sizeof v) || !v[0] || !strcmp(v, "0")) return;
    if (!strcmp(v, "pattern")) {
        B.mode = PATTERN;
        rt_log("background: a test pattern in place of the game's scene, under its interface (XCX_BRIDGE_BACKGROUND)");
    } else if (!strcmp(v, "share")) {
        char l[16];
        B.late = plat_getenv("XCX_BRIDGE_BACKGROUND_LATE", l, sizeof l) && l[0] ? (uint32_t)strtoul(l, NULL, 10) : 4;
        if (!xbg_create(&B.blk, plat_process_id())) {
            rt_log("background: the background block could not be made: the game's own scene is drawn");
            return;
        }
        atexit(close_block);
        B.mode = SHARE;
        char path[512];
        if (plat_getenv("XCX_BRIDGE_BACKGROUND_LOG", path, sizeof path) && path[0] && (B.log = fopen(path, "w")))
            fprintf(B.log, "frame,outcome,stamp,ahead\n");
        rt_log("background: pictures from block %s in place of the game's scene, under its interface, while at most %u "
               "frames old (XCX_BRIDGE_BACKGROUND=share)", B.blk.name, B.late);
    } else {
        rt_log("background: XCX_BRIDGE_BACKGROUND=%s is not known (pattern, share are): the game's own scene is drawn", v);
        return;
    }
    vk_background_on = 1;
    B.outcome = B.last_outcome = NOSCENE;
}

// One line a report: how many frames showed the picture, how many the game's own scene and why.
static void report(void) {
    char why[256];
    size_t n = 0;
    why[0] = 0;
    for (int o = NOSCENE; o < OUTCOMES; o++)
        if (B.count[o]) n += (size_t)snprintf(why + n, sizeof why - n, "%s%u %s", n ? ", " : "", B.count[o], outcome_name[o]);
    if (B.mode == PATTERN)
        rt_log("background: the pattern in %u of the last %u frames%s", B.count[SHOWN], REPORT,
               B.count[NOSCENE] ? " (the others had no scene draw into the window image: a load, a movie)" : "");
    else
        rt_log("background: the shared picture in %u of the last %u frames (%.2f frames old on average, %llu at most; "
               "its camera moved %.2f frames ahead on average)%s%s",
               B.count[SHOWN], REPORT, B.count[SHOWN] ? (double)B.age_sum / B.count[SHOWN] : 0.0,
               (unsigned long long)B.age_max, B.count[SHOWN] ? B.ahead_sum / 1000.0 / B.count[SHOWN] : 0.0,
               n ? "; the game's own picture: " : "", why);
    B.ahead_sum = 0;
    memset(B.count, 0, sizeof B.count);
    B.age_sum = B.age_max = 0;
}

void vk_background_frame(VkImage presented) {
    static int started;
    if (!started) started = 1, start();
    if (!vk_background_on) return;
    if (B.frame) {
        B.count[B.outcome]++;
        if (B.log) {
            // the frame as the draw saw it (the counter the cameras and stamps use); the present has moved it on since
            const int shown = B.outcome == SHOWN;
            fprintf(B.log, "%llu,%s,%llu,%.3f\n",
                    (unsigned long long)(shown ? B.now_shown : __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED) - 1),
                    outcome_name[B.outcome], (unsigned long long)(shown ? B.stamp_shown : 0),
                    shown ? B.ahead_shown / 1000.0 : 0.0);
            if (B.frame % REPORT == 0) fflush(B.log);
        }
        if (B.mode == SHARE && B.outcome != B.last_outcome && B.changes < CHANGES) {   // when it changes, once
            B.changes++;
            if (B.outcome == SHOWN)
                rt_log("background: frame %llu: the shared picture (%ux%u from process %u, stamp %llu)",
                       (unsigned long long)B.frame, B.pic.w, B.pic.h, B.pic.producer, (unsigned long long)B.pic.stamp);
            else
                rt_log("background: frame %llu: the game's own picture (%s)", (unsigned long long)B.frame,
                       outcome_name[B.outcome]);
        }
        B.last_outcome = B.outcome;
        uint32_t total = 0;
        for (int o = 0; o < OUTCOMES; o++) total += B.count[o];
        if (total == REPORT) report();
    }
    if (B.mode == SHARE) xbg_set_now(B.blk.b, __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED), plat_now_ns());
    B.frame++;
    int k = 0;
    for (int i = 0; i < WINDOWS; i++) {
        if (B.win[i].image == presented) { k = i; break; }
        if (B.win[i].frame < B.win[k].frame) k = i;
    }
    B.win[k].image = presented, B.win[k].frame = B.frame;
    B.first = 1, B.outcome = NOSCENE;
}

// An image of the last few presents (as vk_lines.c is_window).
static int is_window(VkImage image) {
    for (int i = 0; i < WINDOWS; i++)
        if (B.win[i].image == image && B.win[i].frame && B.frame - B.win[i].frame < 2 * WINDOWS) return 1;
    return 0;
}

static VkShaderModule module(const uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(vk_ctx()->device, &mi, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

static void pipe_gone(void *p) { vkDestroyPipeline(vk_ctx()->device, (VkPipeline)p, NULL); }

// The layouts: the pattern's (push constants), the picture's (push constants and a pushed storage buffer).
static int layouts(void) {
    VkDevice dev = vk_ctx()->device;
    if (!B.layout) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BgPush)};
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                         .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(dev, &li, NULL, &B.layout) != VK_SUCCESS) B.layout = VK_NULL_HANDLE;
    }
    if (B.mode == SHARE && !B.ilayout) {
        B.push = vk_pipeline_push_fn();
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                               .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                               .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ImgPush)};
        if (B.push && vkCreateDescriptorSetLayout(dev, &dci, NULL, &B.dsl) == VK_SUCCESS) {
            VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                             .pSetLayouts = &B.dsl, .pushConstantRangeCount = 1,
                                             .pPushConstantRanges = &pr};
            if (vkCreatePipelineLayout(dev, &li, NULL, &B.ilayout) != VK_SUCCESS) B.ilayout = VK_NULL_HANDLE;
        }
    }
    return B.layout && (B.mode != SHARE || B.ilayout);
}

// The pipeline for the open pass (kind 0 the pattern, 1 the picture): one triangle over the viewport, no vertex input,
// no blending, the depth buffer (if the pass has one) neither tested nor written.
static int pipeline(VkExec *ex, int kind) {
    Pipe *pp = &B.pp[kind];
    if (pp->pipe && pp->color == ex->pass_color[0] && pp->depth == ex->pass_depth && pp->stencil == ex->pass_stencil)
        return 1;
    VkDevice dev = vk_ctx()->device;
    if (pp->pipe) vk_completion_add(ex->fence, pipe_gone, (void *)pp->pipe), pp->pipe = VK_NULL_HANDLE;
    const int have_layouts = layouts();
    VkShaderModule vs = module(hdr_fullscreen_spv, sizeof hdr_fullscreen_spv),
                   fs = kind ? module(bg_image_spv, sizeof bg_image_spv) : module(bg_pattern_spv, sizeof bg_pattern_spv);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs,
         .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs,
         .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo zs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba = {   // as the scene's draw: every channel replaced
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &ba};
    // with count, as the replay's own draws set them: the recorder thread has a packet for these (vk_rec.h)
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT};
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &ex->pass_color[0],
                                        .depthAttachmentFormat = ex->pass_depth,
                                        .stencilAttachmentFormat = ex->pass_stencil};
    VkGraphicsPipelineCreateInfo gi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                       .pMultisampleState = &ms, .pDepthStencilState = &zs, .pColorBlendState = &cb,
                                       .pDynamicState = &ds, .layout = kind ? B.ilayout : B.layout};
    VkResult r = vs && fs && have_layouts ? vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &pp->pipe)
                                          : VK_ERROR_UNKNOWN;
    if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (fs) vkDestroyShaderModule(dev, fs, NULL);
    if (r != VK_SUCCESS) {
        pp->pipe = VK_NULL_HANDLE, B.failed = 1;
        rt_log("background: the %s's pipeline could not be created (%d): the game's own scene is drawn",
               kind ? "picture" : "pattern", (int)r);
        return 0;
    }
    pp->color = ex->pass_color[0], pp->depth = ex->pass_depth, pp->stencil = ex->pass_stencil;
    rt_log("background: ready to draw the %s (%ux%u, format %d, depth %d)", kind ? "shared picture" : "pattern",
           ex->pass_w, ex->pass_h, (int)pp->color, (int)pp->depth);
    return 1;
}

static void ring_free(void *p) { __atomic_store_n((int *)p, 0, __ATOMIC_RELEASE); }

// A free buffer of at least size bytes: a free one big enough, else a free one made again at that size. -1: all four
// are in frames the GPU has not finished.
static int ring_take(uint64_t size) {
    int pick = -1;
    for (int i = 0; i < RING; i++) {
        if (__atomic_load_n(&B.ring[i].busy, __ATOMIC_ACQUIRE)) continue;
        if (B.ring[i].size >= size) return i;
        if (pick < 0) pick = i;
    }
    if (pick < 0) return -1;
    VmaAllocator vma = vk_ctx()->vma;
    if (B.ring[pick].buf) vmaDestroyBuffer(vma, B.ring[pick].buf, B.ring[pick].alloc);   // free: no frame uses it
    B.ring[pick].buf = VK_NULL_HANDLE, B.ring[pick].size = 0;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                           VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(vma, &bi, &ai, &B.ring[pick].buf, &B.ring[pick].alloc, &info) != VK_SUCCESS) {
        B.ring[pick].buf = VK_NULL_HANDLE;
        return -1;
    }
    B.ring[pick].map = info.pMappedData, B.ring[pick].size = size;
    return pick;
}

static int is_srgb(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

// The newest shared picture into a free buffer, if it is whole and recent enough: the buffer's index, else -1 with
// B.outcome saying why the game's own scene is drawn.
static int shared_picture(void) {
    const uint64_t now = __atomic_load_n(&gfx_counters.frames, __ATOMIC_RELAXED);
    xbg_set_now(B.blk.b, now, plat_now_ns());
    XbgPicture p;
    if (xbg_peek(B.blk.b, &p) == XBG_NONE) return B.outcome = NONE, -1;
    if (!p.w || !p.h || p.w > XBG_MAX_W || p.h > XBG_MAX_H) return B.outcome = TORN, -1;   // being written: next frame
    const int i = ring_take(4ull * p.w * p.h);
    if (i < 0) return B.outcome = BUSY, -1;
    const int r = xbg_read(B.blk.b, &p, B.ring[i].map, (size_t)B.ring[i].size);
    if (r != XBG_OK) return B.outcome = r == XBG_NONE ? NONE : r == XBG_BAD ? BAD : TORN, -1;
    if (p.stamp > now || now - p.stamp > B.late) return B.outcome = LATE, -1;
    vmaFlushAllocation(vk_ctx()->vma, B.ring[i].alloc, 0, 4ull * p.w * p.h);
    B.stamp_shown = p.stamp, B.now_shown = now, B.ahead_shown = p.ahead, B.ahead_sum += p.ahead;
    xbg_set_shown(B.blk.b, p.stamp, now);
    B.age_sum += now - p.stamp;
    if (now - p.stamp > B.age_max) B.age_max = now - p.stamp;
    B.pic = p;
    return i;
}

// Before a draw that is about to be recorded in the open pass, none of it recorded yet. 1: this was the scene's draw
// into the window image and the pattern is recorded in its place (skip the game's draw); 0: draw as usual.
int vk_background_draw(VkExec *ex) {
    if (!B.first || B.failed || !ex->color[0].image || !is_window(ex->color[0].image)) return 0;
    B.first = 0;   // only the frame's first draw there can be the scene's
    if (!vk_exec_scene_draw(ex) || ex->pass_ncolor != 1 || ex->pass_samples != 1) return 0;
    const int kind = B.mode == SHARE;
    int buf = -1;
    if (kind && (buf = shared_picture()) < 0) return 0;   // the game's own scene, B.outcome says why
    if (!pipeline(ex, kind)) return 0;
    VkViewport at = {0, 0, (float)ex->pass_w, (float)ex->pass_h, 0, 1};
    if (ex->has_vp && ex->vp[0][2] >= 1 && ex->vp[0][3] >= 1)
        at.x = ex->vp[0][0], at.y = ex->vp[0][1], at.width = ex->vp[0][2], at.height = ex->vp[0][3];
    const VkRect2D sc = {{0, 0}, {ex->pass_w, ex->pass_h}};
    VkCommandBuffer cb = ex->cb;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pp[kind].pipe);
    vkCmdSetViewportWithCount(cb, 1, &at);
    vkCmdSetScissorWithCount(cb, 1, &sc);
    if (kind) {
        const uint64_t bytes = 4ull * B.pic.w * B.pic.h;
        VkDescriptorBufferInfo bi = {B.ring[buf].buf, 0, bytes};
        VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        rec_push(B.push, cb, VK_PIPELINE_BIND_POINT_GRAPHICS, B.ilayout, 0, 1, &w);
        const ImgPush p = {{at.x, at.y}, {at.width, at.height}, {B.pic.w, B.pic.h}, (uint32_t)is_srgb(ex->pass_color[0])};
        vkCmdPushConstants(cb, B.ilayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        B.ring[buf].busy = 1;   // free again once the GPU finished this frame
        vk_completion_add(ex->fence, ring_free, &B.ring[buf].busy);
    } else {
        const BgPush p = {{at.x, at.y}, {at.width, at.height}, (uint32_t)B.frame};
        vkCmdPushConstants(cb, B.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    }
    vkCmdDraw(cb, 3, 1, 0, 0);
    ex->recorded += 5;
    vk_exec_draw_new_cb();   // the game's next draw binds everything again
    ex->dirty = VK_EXEC_DIRTY_ALL;
    B.outcome = SHOWN;
    return 1;
}
