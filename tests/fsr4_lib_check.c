// Headless check of a Linux FSR 4 library (one that exports AMD's FidelityFX API: ffxCreateContext, ffxQuery,
// ffxDispatch, ffxConfigure, ffxDestroyContext), such as fsr4up-vk's amd_fidelityfx_upscaler_vk.so.
//
// It creates a Vulkan 1.3 device with the features FSR 4's networks need, lists the upscaler versions the library
// offers, creates an upscale context (Quality mode), dispatches a few frames of a smooth synthetic image with a still
// camera and the library's own jitter sequence, reads the output back and compares it with the same image sampled at
// display size. Exit status 0 when the output is finite and close to it.
//
//   clang -std=c2x -O1 tests/fsr4_lib_check.c -o build/fsr4_lib_check -lvulkan -ldl -lm
//   build/fsr4_lib_check /path/to/amd_fidelityfx_upscaler_vk.so [out.ppm]
//
// fsr4up-vk picks its network by itself; FSR4UP_INT8=1 in the environment forces an INT8 one, FSR4UP_VERBOSE=1 prints
// which. The FFX structures and constants are the game's own, runtime/ffx_decls.h (no SDK header). Building with
//   -DFSR4_CHECK_SDK_HEADERS -I<SDK>/Kits/FidelityFX/api/include -I<SDK>/Kits/FidelityFX/upscalers/include
// compares every structure (size and field offsets) and every constant of that header with AMD's, at compile time:
// the check to run after an SDK update.
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <vulkan/vulkan.h>

#include "../runtime/ffx_decls.h"

#ifdef FSR4_CHECK_SDK_HEADERS
#include <stddef.h>
#define __declspec(x)
#include <ffx_api.h>
#include <ffx_api_types.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>
#define SAME(ours, theirs) _Static_assert(sizeof(ours) == sizeof(theirs), #ours " size")
#define AT(ours, f, theirs, g) _Static_assert(offsetof(ours, f) == offsetof(theirs, g), #ours "." #f)
#define EQ(ours, theirs) _Static_assert((uint64_t)(ours) == (uint64_t)(theirs), #ours " == " #theirs)
// structures: every one, every field the game or this check sets or reads
SAME(FxHeader, struct ffxApiHeader); AT(FxHeader, next, struct ffxApiHeader, pNext);
SAME(FxResourceDesc, struct FfxApiResourceDescription);
AT(FxResourceDesc, format, struct FfxApiResourceDescription, format);
AT(FxResourceDesc, usage, struct FfxApiResourceDescription, usage);
SAME(FxResource, struct FfxApiResource); AT(FxResource, desc, struct FfxApiResource, description);
AT(FxResource, state, struct FfxApiResource, state);
SAME(FxVkDevice, VkDeviceContext); AT(FxVkDevice, phys, VkDeviceContext, vkPhysicalDevice);
AT(FxVkDevice, gdpa, VkDeviceContext, vkDeviceProcAddr);
SAME(FxCreateBackendVk, struct ffxCreateBackendVKDesc); AT(FxCreateBackendVk, device, struct ffxCreateBackendVKDesc, deviceContext);
SAME(FxCreateUpscale, struct ffxCreateContextDescUpscale);
AT(FxCreateUpscale, flags, struct ffxCreateContextDescUpscale, flags);
AT(FxCreateUpscale, maxRenderSize, struct ffxCreateContextDescUpscale, maxRenderSize);
AT(FxCreateUpscale, maxUpscaleSize, struct ffxCreateContextDescUpscale, maxUpscaleSize);
AT(FxCreateUpscale, message, struct ffxCreateContextDescUpscale, fpMessage);
SAME(FxCreateUpscaleVersion, struct ffxCreateContextDescUpscaleVersion);
AT(FxCreateUpscaleVersion, version, struct ffxCreateContextDescUpscaleVersion, version);
SAME(FxOverrideVersion, struct ffxOverrideVersion); AT(FxOverrideVersion, versionId, struct ffxOverrideVersion, versionId);
SAME(FxDispatchUpscale, struct ffxDispatchDescUpscale);
#define DISPATCH(f) AT(FxDispatchUpscale, f, struct ffxDispatchDescUpscale, f)
DISPATCH(commandList); DISPATCH(color); DISPATCH(depth); DISPATCH(motionVectors); DISPATCH(exposure); DISPATCH(reactive);
DISPATCH(transparencyAndComposition); DISPATCH(output); DISPATCH(jitterOffset); DISPATCH(motionVectorScale);
DISPATCH(renderSize); DISPATCH(upscaleSize); DISPATCH(enableSharpening); DISPATCH(sharpness); DISPATCH(frameTimeDelta);
DISPATCH(preExposure); DISPATCH(reset); DISPATCH(cameraNear); DISPATCH(cameraFar); DISPATCH(cameraFovAngleVertical);
DISPATCH(viewSpaceToMetersFactor); DISPATCH(flags);
SAME(FxQueryVersions, struct ffxQueryDescGetVersions);
AT(FxQueryVersions, createDescType, struct ffxQueryDescGetVersions, createDescType);
AT(FxQueryVersions, device, struct ffxQueryDescGetVersions, device);
AT(FxQueryVersions, outputCount, struct ffxQueryDescGetVersions, outputCount);
AT(FxQueryVersions, versionIds, struct ffxQueryDescGetVersions, versionIds);
AT(FxQueryVersions, versionNames, struct ffxQueryDescGetVersions, versionNames);
SAME(FxQueryProviderVersion, struct ffxQueryGetProviderVersion);
AT(FxQueryProviderVersion, versionName, struct ffxQueryGetProviderVersion, versionName);
SAME(FxQueryRenderSize, struct ffxQueryDescUpscaleGetRenderResolutionFromQualityMode);
AT(FxQueryRenderSize, outRenderHeight, struct ffxQueryDescUpscaleGetRenderResolutionFromQualityMode, pOutRenderHeight);
SAME(FxQueryPhaseCount, struct ffxQueryDescUpscaleGetJitterPhaseCount);
AT(FxQueryPhaseCount, outPhaseCount, struct ffxQueryDescUpscaleGetJitterPhaseCount, pOutPhaseCount);
SAME(FxQueryJitter, struct ffxQueryDescUpscaleGetJitterOffset);
AT(FxQueryJitter, outY, struct ffxQueryDescUpscaleGetJitterOffset, pOutY);
SAME(FxConfigureDebug, struct ffxConfigureDescGlobalDebug);
AT(FxConfigureDebug, message, struct ffxConfigureDescGlobalDebug, fpMessage);
AT(FxConfigureDebug, debugLevel, struct ffxConfigureDescGlobalDebug, debugLevel);
// constants: every one runtime/ffx_decls.h declares
EQ(FX_OK, FFX_API_RETURN_OK);
EQ(FX_QUERY_GET_VERSIONS, FFX_API_QUERY_DESC_TYPE_GET_VERSIONS); EQ(FX_OVERRIDE_VERSION, FFX_API_DESC_TYPE_OVERRIDE_VERSION);
EQ(FX_QUERY_GET_PROVIDER_VERSION, FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION);
EQ(FX_CONFIGURE_GLOBALDEBUG, FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG);
EQ(FX_CREATE_BACKEND_VK, FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK);
EQ(FX_EFFECT_UPSCALE, FFX_API_EFFECT_ID_UPSCALE); EQ(FX_CREATE_UPSCALE, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE);
EQ(FX_DISPATCH_UPSCALE, FFX_API_DISPATCH_DESC_TYPE_UPSCALE);
EQ(FX_QUERY_RENDER_SIZE, FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE);
EQ(FX_QUERY_PHASE_COUNT, FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT);
EQ(FX_QUERY_JITTER, FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET);
EQ(FX_CREATE_UPSCALE_VERSION, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION);
EQ(FX_UPSCALER_VERSION, FFX_UPSCALER_VERSION); EQ(FX_QUALITY_MODE_QUALITY, FFX_UPSCALE_QUALITY_MODE_QUALITY);
EQ(FX_ENABLE_DEPTH_INFINITE, FFX_UPSCALE_ENABLE_DEPTH_INFINITE);
EQ(FX_ENABLE_DEBUG_CHECKING, FFX_UPSCALE_ENABLE_DEBUG_CHECKING);
EQ(FX_ENABLE_NON_LINEAR_COLORSPACE, FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE);
EQ(FX_DISPATCH_NON_LINEAR_COLOR_SRGB, FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB);
EQ(FX_FORMAT_RGBA16F, FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT); EQ(FX_FORMAT_RGBA8_UNORM, FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM);
EQ(FX_FORMAT_R11G11B10F, FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT);
EQ(FX_FORMAT_RGB10A2_UNORM, FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM);
EQ(FX_FORMAT_RG16F, FFX_API_SURFACE_FORMAT_R16G16_FLOAT); EQ(FX_FORMAT_R8_UNORM, FFX_API_SURFACE_FORMAT_R8_UNORM);
EQ(FX_FORMAT_R32F, FFX_API_SURFACE_FORMAT_R32_FLOAT);
EQ(FX_TEXTURE2D, FFX_API_RESOURCE_TYPE_TEXTURE2D); EQ(FX_USAGE_READ_ONLY, FFX_API_RESOURCE_USAGE_READ_ONLY);
EQ(FX_USAGE_UAV, FFX_API_RESOURCE_USAGE_UAV); EQ(FX_USAGE_DEPTHTARGET, FFX_API_RESOURCE_USAGE_DEPTHTARGET);
EQ(FX_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
EQ(FX_STATE_COMPUTE_READ, FFX_API_RESOURCE_STATE_COMPUTE_READ);
EQ(FX_DEBUG_ERRORS_WARNINGS, FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS);
EQ(FX_DEBUG_VERBOSE, FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_VERBOSE);
#endif

#define CHECK_VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: VkResult %d\n", #x, r_); exit(2); } } while (0)
#define CHECK_FX(x) do { uint32_t r_ = (x); if (r_ != FX_OK) { fprintf(stderr, "%s: FFX return %u\n", #x, r_); exit(2); } } while (0)

static VkPhysicalDevice g_phys;
static VkDevice g_dev;
static VkPhysicalDeviceMemoryProperties g_mem;

static void on_message(uint32_t type, const wchar_t *message) { fprintf(stderr, "ffx %s: %ls\n", type ? "warning" : "error", message); }

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mem.memoryTypeCount; i++)
        if ((bits & 1u << i) && (g_mem.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type\n"); exit(2);
}

typedef struct { VkImage image; VkDeviceMemory memory; VkImageCreateInfo info; } Image;

static Image make_image(VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    Image im = {.info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED}};
    CHECK_VK(vkCreateImage(g_dev, &im.info, NULL, &im.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g_dev, im.image, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
        .memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CHECK_VK(vkAllocateMemory(g_dev, &ai, NULL, &im.memory));
    CHECK_VK(vkBindImageMemory(g_dev, im.image, im.memory, 0));
    return im;
}

// The FFX description of an image, as AMD's ffxApiGetImageResourceDescriptionVK (ffx_api_vk.h) builds it.
static FxResource fx_image(const Image *im, uint32_t format, uint32_t state) {
    uint32_t usage = (im->info.usage & VK_IMAGE_USAGE_STORAGE_BIT) ? FX_USAGE_UAV : 0;
    if (im->info.format == VK_FORMAT_D32_SFLOAT) usage |= FX_USAGE_DEPTHTARGET;
    return (FxResource){im->image, {FX_TEXTURE2D, format, im->info.extent.width, im->info.extent.height, 1, 1, 0, usage}, state};
}

static void barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .subresourceRange = {aspect, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// The test image, a smooth function of the normalized position: red and green ramps, blue a few sine periods.
static void scene(float u, float v, float rgb[3]) {
    rgb[0] = u; rgb[1] = v;
    rgb[2] = 0.5f + 0.3f * sinf(6.2831853f * (3.0f * u + 2.0f * v));
}

static bool has_extension(const VkExtensionProperties *ext, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(ext[i].extensionName, name)) return true;
    return false;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <amd_fidelityfx_upscaler_vk.so> [out.ppm]\n", argv[0]); return 2; }
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    PfnCreate fxCreate = (PfnCreate)dlsym(lib, "ffxCreateContext");
    PfnDestroy fxDestroy = (PfnDestroy)dlsym(lib, "ffxDestroyContext");
    PfnConfigure fxConfigure = (PfnConfigure)dlsym(lib, "ffxConfigure");
    PfnQuery fxQuery = (PfnQuery)dlsym(lib, "ffxQuery");
    PfnDispatch fxDispatch = (PfnDispatch)dlsym(lib, "ffxDispatch");
    if (!fxCreate || !fxDestroy || !fxConfigure || !fxQuery || !fxDispatch) { fprintf(stderr, "missing FFX entry points\n"); return 2; }

    // ---- instance and the first discrete GPU (else the first one)
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "fsr4_lib_check", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    CHECK_VK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t np = 8;
    VkPhysicalDevice pds[8];
    CHECK_VK(vkEnumeratePhysicalDevices(inst, &np, pds));
    g_phys = pds[0];
    for (uint32_t i = 0; i < np; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { g_phys = pds[i]; break; }
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(g_phys, &props);
    vkGetPhysicalDeviceMemoryProperties(g_phys, &g_mem);
    printf("device: %s\n", props.deviceName);

    // ---- the features FSR 4's networks need (fsr4up-vk README, "Requirements"), each enabled where supported
    uint32_t next = 0;
    CHECK_VK(vkEnumerateDeviceExtensionProperties(g_phys, NULL, &next, NULL));
    VkExtensionProperties *ext = calloc(next, sizeof *ext);
    CHECK_VK(vkEnumerateDeviceExtensionProperties(g_phys, NULL, &next, ext));
    const bool has_coop = has_extension(ext, next, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
    const bool has_f8 = has_extension(ext, next, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
    const bool has_deriv = has_extension(ext, next, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
    const bool has_drm = has_extension(ext, next, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME);   // (fsr4up-vk reads the GPU family through it)
    const char *ext_on[4];
    uint32_t n_ext = 0;
    if (has_coop) ext_on[n_ext++] = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
    if (has_f8) ext_on[n_ext++] = VK_EXT_SHADER_FLOAT8_EXTENSION_NAME;
    if (has_deriv) ext_on[n_ext++] = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
    if (has_drm) ext_on[n_ext++] = VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME;

    // what the device supports, then the same structures holding only the wanted features (chained only for the
    // extensions that are there)
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR deriv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    VkPhysicalDeviceShaderFloat8FeaturesEXT f8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coop = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    VkPhysicalDeviceVulkan11Features v11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12};
    VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v11};
    void *tail = NULL;
    if (has_deriv) deriv.pNext = tail, tail = &deriv;
    if (has_f8) f8.pNext = tail, tail = &f8;
    if (has_coop) coop.pNext = tail, tail = &coop;
    v13.pNext = tail;
    vkGetPhysicalDeviceFeatures2(g_phys, &have);

    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR deriv_on = {deriv.sType, .computeDerivativeGroupLinear = deriv.computeDerivativeGroupLinear};
    VkPhysicalDeviceShaderFloat8FeaturesEXT f8_on = {f8.sType, .shaderFloat8 = f8.shaderFloat8,
        .shaderFloat8CooperativeMatrix = f8.shaderFloat8CooperativeMatrix};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR coop_on = {coop.sType, .cooperativeMatrix = coop.cooperativeMatrix};
    tail = NULL;
    if (has_deriv) deriv_on.pNext = tail, tail = &deriv_on;
    if (has_f8) f8_on.pNext = tail, tail = &f8_on;
    if (has_coop) coop_on.pNext = tail, tail = &coop_on;
    VkPhysicalDeviceVulkan13Features v13_on = {v13.sType, tail,
        .subgroupSizeControl = v13.subgroupSizeControl, .shaderIntegerDotProduct = v13.shaderIntegerDotProduct};
    VkPhysicalDeviceVulkan12Features v12_on = {v12.sType, &v13_on, .shaderInt8 = v12.shaderInt8, .shaderFloat16 = v12.shaderFloat16,
        .vulkanMemoryModel = v12.vulkanMemoryModel};
    VkPhysicalDeviceVulkan11Features v11_on = {v11.sType, &v12_on, .storageBuffer16BitAccess = v11.storageBuffer16BitAccess,
        .variablePointers = v11.variablePointers, .variablePointersStorageBuffer = v11.variablePointersStorageBuffer};
    VkPhysicalDeviceFeatures2 on = {have.sType, &v11_on, .features = {.shaderInt16 = have.features.shaderInt16,
        .shaderStorageImageWriteWithoutFormat = have.features.shaderStorageImageWriteWithoutFormat,
        .shaderStorageImageExtendedFormats = have.features.shaderStorageImageExtendedFormats}};
    printf("features: cooperativeMatrix %d shaderFloat8 %d/%d integerDotProduct %d derivativeGroupLinear %d\n",
           coop_on.cooperativeMatrix, f8_on.shaderFloat8, f8_on.shaderFloat8CooperativeMatrix, v13_on.shaderIntegerDotProduct,
           deriv_on.computeDerivativeGroupLinear);

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, NULL);
    VkQueueFamilyProperties qf[16];
    nq = nq > 16 ? 16 : nq;
    vkGetPhysicalDeviceQueueFamilyProperties(g_phys, &nq, qf);
    uint32_t family = 0;
    while (family < nq && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &on, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext_on};
    CHECK_VK(vkCreateDevice(g_phys, &dci, NULL, &g_dev));
    VkQueue queue;
    vkGetDeviceQueue(g_dev, family, 0, &queue);

    // ---- the library: versions on offer, render size, context
    FxConfigureDebug dbg = {{FX_CONFIGURE_GLOBALDEBUG}, 0, on_message, FX_DEBUG_VERBOSE};
    fxConfigure(NULL, &dbg.header);
    FxVkDevice vkdev = {g_dev, g_phys, vkGetDeviceProcAddr};
    uint64_t count = 8, ids[8];
    const char *names[8];
    FxQueryVersions qv = {{FX_QUERY_GET_VERSIONS}, FX_CREATE_UPSCALE, &vkdev, &count, ids, names};
    CHECK_FX(fxQuery(NULL, &qv.header));
    printf("upscaler versions: %llu\n", (unsigned long long)count);
    for (uint64_t i = 0; i < count && i < 8; i++) printf("  %#llx %s\n", (unsigned long long)ids[i], names[i]);
    if (!count) { fprintf(stderr, "the library offers no upscaler on this device\n"); return 1; }

    const uint32_t DW = 1280, DH = 720;
    uint32_t RW = 0, RH = 0;
    FxQueryRenderSize qr = {{FX_QUERY_RENDER_SIZE}, DW, DH, FX_QUALITY_MODE_QUALITY, &RW, &RH};
    CHECK_FX(fxQuery(NULL, &qr.header));
    int32_t phases = 0;
    FxQueryPhaseCount qp = {{FX_QUERY_PHASE_COUNT}, RW, DW, &phases};
    CHECK_FX(fxQuery(NULL, &qp.header));
    printf("Quality: render %ux%u -> display %ux%u, %d jitter phases\n", RW, RH, DW, DH, phases);

    FxCreateBackendVk backend = {{FX_CREATE_BACKEND_VK}, vkdev};
    FxCreateUpscale cu = {{FX_CREATE_UPSCALE, &backend.header}, 0, {RW, RH}, {DW, DH}, on_message};
    void *ctx = NULL;
    CHECK_FX(fxCreate(&ctx, &cu.header, NULL));
    FxQueryProviderVersion pv = {{FX_QUERY_GET_PROVIDER_VERSION}};
    CHECK_FX(fxQuery(&ctx, &pv.header));
    printf("provider: %#llx %s\n", (unsigned long long)pv.versionId, pv.versionName ? pv.versionName : "(none)");

    // ---- inputs: colour (the scene at render size), depth 0.5, zero motion; the output at display size
    const VkImageUsageFlags in_usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Image color = make_image(VK_FORMAT_R16G16B16A16_SFLOAT, RW, RH, in_usage);
    Image depth = make_image(VK_FORMAT_D32_SFLOAT, RW, RH, in_usage);
    Image motion = make_image(VK_FORMAT_R16G16_SFLOAT, RW, RH, in_usage);
    Image output = make_image(VK_FORMAT_R16G16B16A16_SFLOAT, DW, DH, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    VkDeviceSize staging_size = (VkDeviceSize)DW * DH * 8;   // (the larger of the colour upload and the output readback)
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = staging_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer staging;
    CHECK_VK(vkCreateBuffer(g_dev, &bci, NULL, &staging));
    VkMemoryRequirements breq;
    vkGetBufferMemoryRequirements(g_dev, staging, &breq);
    VkMemoryAllocateInfo bai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = breq.size,
        .memoryTypeIndex = memory_type(breq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory staging_mem;
    CHECK_VK(vkAllocateMemory(g_dev, &bai, NULL, &staging_mem));
    CHECK_VK(vkBindBufferMemory(g_dev, staging, staging_mem, 0));
    _Float16 *host;
    CHECK_VK(vkMapMemory(g_dev, staging_mem, 0, VK_WHOLE_SIZE, 0, (void **)&host));
    for (uint32_t y = 0; y < RH; y++)
        for (uint32_t x = 0; x < RW; x++) {
            float c[3];
            scene((x + 0.5f) / RW, (y + 0.5f) / RH, c);
            _Float16 *p = host + ((size_t)y * RW + x) * 4;
            p[0] = (_Float16)c[0], p[1] = (_Float16)c[1], p[2] = (_Float16)c[2], p[3] = (_Float16)1;
        }

    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = family};
    VkCommandPool pool;
    CHECK_VK(vkCreateCommandPool(g_dev, &cpci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK_VK(vkAllocateCommandBuffers(g_dev, &cbai, &cb));
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK_VK(vkCreateFence(g_dev, &fci, NULL, &fence));
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    const VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
#define RUN(...) do { CHECK_VK(vkBeginCommandBuffer(cb, &begin)); __VA_ARGS__; CHECK_VK(vkEndCommandBuffer(cb)); \
        CHECK_VK(vkQueueSubmit(queue, 1, &submit, fence)); CHECK_VK(vkWaitForFences(g_dev, 1, &fence, VK_TRUE, UINT64_MAX)); \
        CHECK_VK(vkResetFences(g_dev, 1, &fence)); } while (0)

    RUN({
        const VkImageLayout dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        barrier(cb, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        barrier(cb, motion.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        barrier(cb, output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        VkBufferImageCopy bic = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {RW, RH, 1}};
        vkCmdCopyBufferToImage(cb, staging, color.image, dst, 1, &bic);
        VkClearDepthStencilValue half = {0.5f, 0};
        VkImageSubresourceRange dr = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, cr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cb, depth.image, dst, &half, 1, &dr);
        VkClearColorValue zero = {{0}};
        vkCmdClearColorImage(cb, motion.image, dst, &zero, 1, &cr);
        vkCmdClearColorImage(cb, output.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &cr);
        barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, dst, ro);
        barrier(cb, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, dst, ro);
        barrier(cb, motion.image, VK_IMAGE_ASPECT_COLOR_BIT, dst, ro);
    });

    // ---- frames: a still camera through the library's jitter sequence (the scene is smooth, so it is not re-rendered
    // per jitter: the error that leaves is under half a render pixel of a ramp, far below the tolerances below)
    const int FRAMES = 16;
    for (int f = 0; f < FRAMES; f++) {
        float jx = 0, jy = 0;
        FxQueryJitter qj = {{FX_QUERY_JITTER}, f % phases, phases, &jx, &jy};
        CHECK_FX(fxQuery(&ctx, &qj.header));
        FxDispatchUpscale d = {{FX_DISPATCH_UPSCALE}, cb,
            fx_image(&color, FX_FORMAT_RGBA16F, FX_STATE_COMPUTE_READ), fx_image(&depth, FX_FORMAT_R32F, FX_STATE_COMPUTE_READ),
            fx_image(&motion, FX_FORMAT_RG16F, FX_STATE_COMPUTE_READ), {0}, {0}, {0},
            fx_image(&output, FX_FORMAT_RGBA16F, FX_STATE_UNORDERED_ACCESS),
            {jx, jy}, {(float)RW, (float)RH}, {RW, RH}, {DW, DH},
            false, 0, 16.6f, 1.0f, f == 0, 0.1f, 1000.0f, 1.0f, 1.0f, 0};
        RUN(CHECK_FX(fxDispatch(&ctx, &d.header)));
    }

    // ---- readback and comparison with the scene sampled at display size
    RUN({
        barrier(cb, output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy bic = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {DW, DH, 1}};
        vkCmdCopyImageToBuffer(cb, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1, &bic);
    });
    double sum_err = 0, max_err = 0, sum[3] = {0};
    size_t bad = 0;
    for (uint32_t y = 0; y < DH; y++)
        for (uint32_t x = 0; x < DW; x++) {
            float want[3];
            scene((x + 0.5f) / DW, (y + 0.5f) / DH, want);
            const _Float16 *p = host + ((size_t)y * DW + x) * 4;
            for (int c = 0; c < 3; c++) {
                float v = (float)p[c];
                if (!isfinite(v)) { bad++; continue; }
                double e = fabs(v - want[c]);
                sum_err += e, sum[c] += v;
                if (e > max_err) max_err = e;
            }
        }
    const double n = (double)DW * DH;
    const double mean_err = sum_err / (3 * n);
    printf("output: mean rgb %.4f %.4f %.4f (scene 0.5 0.5 ~0.5), mean abs error %.5f, max %.4f, non-finite %zu\n",
           sum[0] / n, sum[1] / n, sum[2] / n, mean_err, max_err, bad);
    if (argc > 2) {
        FILE *f = fopen(argv[2], "wb");
        if (f) {
            fprintf(f, "P6 %u %u 255\n", DW, DH);
            for (size_t i = 0; i < (size_t)DW * DH; i++)
                for (int c = 0; c < 3; c++) {
                    float v = (float)host[i * 4 + c];
                    fputc(v <= 0 || !isfinite(v) ? 0 : v >= 1 ? 255 : (int)(v * 255 + 0.5f), f);
                }
            fclose(f);
        }
    }

    CHECK_VK(vkDeviceWaitIdle(g_dev));
    CHECK_FX(fxDestroy(&ctx, NULL));
    vkDestroyFence(g_dev, fence, NULL);
    vkDestroyCommandPool(g_dev, pool, NULL);
    vkUnmapMemory(g_dev, staging_mem);
    vkDestroyBuffer(g_dev, staging, NULL);
    vkFreeMemory(g_dev, staging_mem, NULL);
    Image *ims[] = {&color, &depth, &motion, &output};
    for (int i = 0; i < 4; i++) vkDestroyImage(g_dev, ims[i]->image, NULL), vkFreeMemory(g_dev, ims[i]->memory, NULL);
    vkDestroyDevice(g_dev, NULL);
    vkDestroyInstance(inst, NULL);
    const bool ok = bad == 0 && mean_err < 0.01 && max_err < 0.15;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
