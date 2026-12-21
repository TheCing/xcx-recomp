// XCX_BRIDGE_BACKGROUND=pattern: a test pattern in place of the game's 3D scene, under its interface (milestone 6 of
// docs/xcx-unreal-bridge.md, "A background under the interface"). It shows where a picture from elsewhere (an Unreal
// viewer's) would go, and which of the game's screens are drawn over the scene and which in it.
//
// Where: the game brings its finished scene into the window image it presents with one draw, the frame's first draw
// into that image (vk_exec_draw.c vk_exec_scene_draw: the FXAA and scaling pass, or the plain copy at render scale
// 100). Everything drawn into the image after it is the interface. This file records the pattern in place of that draw,
// in its pass and over its viewport, and the game's draw is skipped; the interface then draws over the pattern as it
// would over the scene. A frame without that draw (a load; a movie) keeps its own picture, and the log counts such
// frames. With DLSS too the scene reaches the window image through that draw (measured at 1920x1080, 2026-12-21).
//
// The pattern (runtime/shaders/bg_pattern.frag) is pure colours with the frame's number along the bottom, so
// tools/xcx_background_check.py can tell pattern from interface pixel by pixel in the game's screenshots.
//
// Read once, at the first present, as a test setting; off: one test a draw and one a present.

#include <string.h>
#include "bg_pattern_spv.h"
#include "hdr_fullscreen_spv.h"
#include "host.h"
#include "platform/platform.h"
#include "vk.h"
#include "vk_exec.h"

int vk_background_on;   // the setting: vk_exec_draw.c asks vk_background_draw only then

// The thread that prepares the draws keeps all of this; the presents run on it too, in order (vk_backend.c).
enum { WINDOWS = 4, REPORT = 600 };
static struct {
    struct { VkImage image; uint64_t frame; } win[WINDOWS];   // the images presented last
    uint64_t frame;                                           // presents so far
    int first;                                                // the frame's first draw into a window image is to come
    int drawn;                                                // the pattern is in this frame
    uint32_t with, without;                                   // frames since the last report, with and without it
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkFormat color, depth, stencil;                           // pipe's
    int failed;                                               // no pipeline: off for good
} B;

typedef struct { float origin[2], size[2]; uint32_t frame; } BgPush;

static void start(void) {
    char v[16];
    if (!plat_getenv("XCX_BRIDGE_BACKGROUND", v, sizeof v) || !v[0] || !strcmp(v, "0")) return;
    if (strcmp(v, "pattern")) {
        rt_log("background: XCX_BRIDGE_BACKGROUND=%s is not known (pattern is): the game's own scene is drawn", v);
        return;
    }
    vk_background_on = 1;
    rt_log("background: a test pattern in place of the game's scene, under its interface (XCX_BRIDGE_BACKGROUND)");
}

void vk_background_frame(VkImage presented) {
    static int started;
    if (!started) started = 1, start();
    if (!vk_background_on) return;
    if (B.frame) {
        if (B.drawn) B.with++; else B.without++;
        if (B.with + B.without == REPORT) {
            rt_log("background: the pattern in %u of the last %u frames%s", B.with, REPORT,
                   B.without ? " (the others had no scene draw into the window image: a load, a movie)" : "");
            B.with = B.without = 0;
        }
    }
    B.frame++;
    int k = 0;
    for (int i = 0; i < WINDOWS; i++) {
        if (B.win[i].image == presented) { k = i; break; }
        if (B.win[i].frame < B.win[k].frame) k = i;
    }
    B.win[k].image = presented, B.win[k].frame = B.frame;
    B.first = 1, B.drawn = 0;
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

// The pipeline for the open pass: one triangle over the viewport, no vertex input, no blending, the depth buffer (if
// the pass has one) neither tested nor written.
static int pipeline(VkExec *ex) {
    if (B.pipe && B.color == ex->pass_color[0] && B.depth == ex->pass_depth && B.stencil == ex->pass_stencil) return 1;
    VkDevice dev = vk_ctx()->device;
    if (B.pipe) vk_completion_add(ex->fence, pipe_gone, (void *)B.pipe), B.pipe = VK_NULL_HANDLE;
    if (!B.layout) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BgPush)};
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                         .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(dev, &li, NULL, &B.layout) != VK_SUCCESS) B.layout = VK_NULL_HANDLE;
    }
    VkShaderModule vs = module(hdr_fullscreen_spv, sizeof hdr_fullscreen_spv),
                   fs = module(bg_pattern_spv, sizeof bg_pattern_spv);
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
                                       .pDynamicState = &ds, .layout = B.layout};
    VkResult r = vs && fs && B.layout ? vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &B.pipe)
                                      : VK_ERROR_UNKNOWN;
    if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (fs) vkDestroyShaderModule(dev, fs, NULL);
    if (r != VK_SUCCESS) {
        B.pipe = VK_NULL_HANDLE, B.failed = 1;
        rt_log("background: the pattern's pipeline could not be created (%d): the game's own scene is drawn", (int)r);
        return 0;
    }
    B.color = ex->pass_color[0], B.depth = ex->pass_depth, B.stencil = ex->pass_stencil;
    rt_log("background: ready to draw the pattern (%ux%u, format %d, depth %d)", ex->pass_w, ex->pass_h, (int)B.color,
           (int)B.depth);
    return 1;
}

// Before a draw that is about to be recorded in the open pass, none of it recorded yet. 1: this was the scene's draw
// into the window image and the pattern is recorded in its place (skip the game's draw); 0: draw as usual.
int vk_background_draw(VkExec *ex) {
    if (!B.first || B.failed || !ex->color[0].image || !is_window(ex->color[0].image)) return 0;
    B.first = 0;   // only the frame's first draw there can be the scene's
    if (!vk_exec_scene_draw(ex) || ex->pass_ncolor != 1 || ex->pass_samples != 1 || !pipeline(ex)) return 0;
    VkViewport at = {0, 0, (float)ex->pass_w, (float)ex->pass_h, 0, 1};
    if (ex->has_vp && ex->vp[0][2] >= 1 && ex->vp[0][3] >= 1)
        at.x = ex->vp[0][0], at.y = ex->vp[0][1], at.width = ex->vp[0][2], at.height = ex->vp[0][3];
    const BgPush p = {{at.x, at.y}, {at.width, at.height}, (uint32_t)B.frame};
    const VkRect2D sc = {{0, 0}, {ex->pass_w, ex->pass_h}};
    VkCommandBuffer cb = ex->cb;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pipe);
    vkCmdSetViewportWithCount(cb, 1, &at);
    vkCmdSetScissorWithCount(cb, 1, &sc);
    vkCmdPushConstants(cb, B.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    vkCmdDraw(cb, 3, 1, 0, 0);
    ex->recorded += 5;
    vk_exec_draw_new_cb();   // the game's next draw binds everything again
    ex->dirty = VK_EXEC_DIRTY_ALL;
    B.drawn = 1;
    return 1;
}
