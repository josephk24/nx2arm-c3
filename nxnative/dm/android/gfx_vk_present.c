// Android port, Vulkan backend: presentation (see gfx_vk.h).
// With a window (the app's ANativeWindow, dm_front_window): the game's swap chain texture is scaled into a Vulkan swapchain image (aspect kept, black borders) and
// presented with FIFO (vsync) pacing. Headless (dmhost from adb shell): frames are counted, and DM_VK_SHOT=n1,n2,... writes those presented frames as PPM files to
// DM_VK_SHOT_DIR (default DM_ROOT), which is how a run without a screen is checked.
#include "gfx_vk.h"
#include "gfx_vk_lsfg.h"
#ifdef DM_LINUX
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <unistd.h>
#endif
#include "dm_pacing.h"   // the frame-pacing policy
#include <android/native_window.h>
#ifndef DM_LINUX
#include <jni.h>
#endif
#include <errno.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "overlay_layout.h"
#include "pixel_font.h"
#include "c3_car_icons.h"
#include "ui_font.h"
#include "overlay_vert.spv.h"
#include "overlay_frag.spv.h"
#include "rot_vert.spv.h"
#include "rot_frag.spv.h"
static int framegen_display_clock(void);
#include "sr_vert.spv.h"
#include "sr_frag.spv.h"

__attribute__((weak)) ANativeWindow *dm_front_window(void) { return NULL; }
__attribute__((weak)) int dm_external_active(void) { return 0; }
__attribute__((weak)) int dm_overlay_dpi(void) { return 0; }
static uint64_t g_presents;
uint64_t vk_present_count(void) { return g_presents; }   // nx2arm-c3: [c3b2t] / [c3clr]
// Vulkan present IDs include generated frames and overlay redraws; only real frames have NVN tickets.
enum { PRES_TIMES = 64 };
static struct { uint64_t ticket, ns, ready_ns; } g_pres_t[PRES_TIMES];
static struct { uint32_t id; uint64_t ticket; int generated; } g_pres_ids[PRES_TIMES];
static pthread_mutex_t g_pres_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_pres_recorded;   // display times recorded so far (present_time_record): none after 240 presents with display timing on, the hand-over time stands in
static uint64_t g_real_displayed, g_generated_displayed;   // excludes pause menu redraws
static struct { uint64_t total_ns, max_ns; unsigned samples; } g_real_latency;   // driver feedback, under g_present_mu
static void present_time_begin(uint64_t ticket, uint64_t ns, uint64_t ready_ns) {   // ns: the time to report now (no display times on this device), or 0 for the display's
    pthread_mutex_lock(&g_pres_mu);
    g_pres_t[ticket % PRES_TIMES] = (typeof(g_pres_t[0])){ticket, ns, ready_ns};
    pthread_mutex_unlock(&g_pres_mu);
}
static void present_time_map(uint32_t id, uint64_t ticket, int generated) {   // under g_present_mu
    g_pres_ids[id % PRES_TIMES] = (typeof(g_pres_ids[0])){id, ticket, generated};
}
static void present_time_record(uint32_t id, uint64_t ns) {   // the present thread, under g_present_mu
    typeof(g_pres_ids[0]) *m = &g_pres_ids[id % PRES_TIMES];
    if (m->id != id || !ns) return;
    uint64_t ticket = m->ticket;
    if (m->generated) ++g_generated_displayed;
    else if (ticket) ++g_real_displayed;
    m->ticket = 0;
    m->generated = 0;
    if (!ticket) return;
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p = &g_pres_t[ticket % PRES_TIMES];
    if (p->ticket == ticket) {
        p->ns = ns;
        if (p->ready_ns && ns >= p->ready_ns) {
            uint64_t latency = ns - p->ready_ns;
            g_real_latency.total_ns += latency;
            if (latency > g_real_latency.max_ns) g_real_latency.max_ns = latency;
            ++g_real_latency.samples;
        }
    }
    pthread_mutex_unlock(&g_pres_mu); g_pres_recorded++;
}
static void present_time_reset(void) {   // the old swapchain's pending results cannot describe the new one
    memset(g_pres_ids, 0, sizeof g_pres_ids);
    pthread_mutex_lock(&g_pres_mu); memset(g_pres_t, 0, sizeof g_pres_t); pthread_mutex_unlock(&g_pres_mu);
}
static double present_time_get(uint64_t ticket) {
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p = &g_pres_t[ticket % PRES_TIMES];
    double t = ticket && p->ticket == ticket ? p->ns / 1e9 : 0;
    pthread_mutex_unlock(&g_pres_mu);
    return t;
}
#ifdef DM_LINUX
static void surface_retire(VkSurfaceKHR s);
static _Atomic unsigned long g_obs_pres; unsigned long dm_obs_vk_pres(void) { return atomic_load(&g_obs_pres); }   // defined here, the getters may be absent in the null build   // a surface for the window's thread to destroy (the handshake block below swap_destroy)
static int swap_make(void);              // the test card, ahead of its definition, presents through it
#endif
static VkSurfaceKHR g_surf; static VkSwapchainKHR g_swap; static VkImage g_simg[8]; static uint32_t g_nsimg; static VkExtent2D g_sext; static VkFormat g_sfmt;
static uint64_t g_real_presented, g_generated_presented;   // successful hand-overs, not measured display times
// The swapchain's format follows the window texture's sRGB-ness: a blit from an sRGB image into a UNORM one decodes to linear and stores that unencoded, which darkened the whole
// picture (Donkey Kong Country Returns HD presents RGBA8_SRGB, NVN format 0x38; issue #4). The Switch scans the window texture's bytes out as they are, and an SRGB -> SRGB blit
// decodes and encodes them again. UNORM games keep the UNORM swapchain. The overlay drawn after the blit is encoded too in an sRGB swapchain, so it shows a little lighter there
static VkFormat g_want = VK_FORMAT_R8G8B8A8_UNORM;
static VkSemaphore g_acq[8], g_done_sem[8]; static VkFence g_pfence[8]; static VkCommandPool g_ppool; static VkCommandBuffer g_pcb[8]; static uint32_t g_pi;
static ANativeWindow *g_win;
static VkImageView g_sview[8];
// Where the game's picture lies in the window (fractions: x, y, width, height; aspect kept, black borders around it), for the front end's touch points, which hle_touch.c
// takes relative to the picture: normalized by the whole window, a tap in Unpacking's 3040x1904 window (97 px borders) was off by up to 5% of the height
static _Atomic int g_c3_logo_w;   // (c3loghi1) the whole picture's width while a logo's part of it is shown, 0 otherwise
static _Atomic uint32_t g_pic[4] = {0, 0, 1u << 20, 1u << 20};
static void vk_pic_set(float x, float y, float w, float h) { atomic_store(&g_pic[0], (uint32_t)(x * (1 << 20))); atomic_store(&g_pic[1], (uint32_t)(y * (1 << 20))); atomic_store(&g_pic[2], (uint32_t)(w * (1 << 20))); atomic_store(&g_pic[3], (uint32_t)(h * (1 << 20))); }
void dm_picture_rect(float r[4]) { for (int i = 0; i < 4; i++) r[i] = (float)atomic_load(&g_pic[i]) / (1 << 20); }
__attribute__((weak)) int dm_overlay_visible(void) { return 0; }
__attribute__((weak)) int dm_profile_restart(void) { return 0; }   // front_android.c: the profile row's quality set differs from the one loaded at launch
__attribute__((weak)) float dm_overlay_scale(void) { return 1; }
__attribute__((weak)) void dm_overlay_knob(int stick, float *dx, float *dy) { (void)stick; *dx = *dy = 0; }
__attribute__((weak)) int dm_overlay_stick_zone(void) { return 0; }   // front_android.c: the pause menu's Stick area (settings.txt stick_zone=)
__attribute__((weak)) int dm_overlay_stick_at(int stick, float W, float H, float b[4]) { (void)stick; (void)W; (void)H; (void)b; return 0; }
__attribute__((weak)) int64_t dm_overlay_pressed(int ctl, uint64_t bit) { (void)ctl; (void)bit; return 0; }
__attribute__((weak)) int dm_menu_state(void) { return -1; }
int dm_c3_solo(void) __attribute__((weak));   // (c3riga1) front_android.c: the one row of the menu that is left on the screen, its item + 1; 0 the whole menu
int dm_menu_sel(void) __attribute__((weak));   // front_android.c: the highlighted row (one more than the state's four bits hold)
__attribute__((weak)) int dm_menu_scroll_position(void) { return 0; }
__attribute__((weak)) int dm_menu_row_off(int item) { (void)item; return 0; }   // (c3menu18) front_android.c: a row that counts only with another one on
__attribute__((weak)) int dm_menu_audio_available(void) { return 0; }
__attribute__((weak)) int dm_menu_lossless_import_available(void) { return 0; }   // front_android.c: the App shell's document picker; the Linux front has none
__attribute__((weak)) int dm_menu_lang_available(void) { return 0; }   // (c3lang2) front_android.c: italian=1 in settings.txt
__attribute__((weak)) int dm_fps_opts(void) { return FPSO_DEFAULT; }   // front_android.c: the counter's options, packed (overlay_layout.h fpso_*)
__attribute__((weak)) int dm_overlay_fps(void) { return 0; }   // front_android.c: the pause menu's Show FPS
__attribute__((weak)) int dm_framegen_enabled(void) { return 0; }
__attribute__((weak)) int dm_framegen_target(void) { return 0; }
void dm_perf_framegen_rate(int fps);
__attribute__((weak)) int dm_game_held(void) { return 0; }
__attribute__((weak)) int dm_overlay_sr(void) { return 0; }   // front_android.c: the pause menu's Super resolution (settings.txt sr=)
static int c3_hub_blink_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_HUB_BLINK"); v = !(e && atoi(e) == 0); } uint32_t dm_c3_ctx_mask(void); return v && dm_c3_ctx_mask() == ~0u; }   // (c3noblink2) the gear / tab blink for + and - only on the game's own pad, not inside a game menu (the objectives screen asks again from its gamepad hints); DM_C3_HUB_BLINK=0 turns the blink off
static int c3_blink_start_ok(int64_t nowns, uint32_t hm) { static int64_t last = -1000000000000LL; (void)last; last = nowns; LOG("[c3blink] the game asked for %s%s: the gear / tab blink", (hm & DM_BTN_PLUS) ? "+" : "", (hm & DM_BTN_MINUS) ? "-" : ""); return 1; }   // (c3noblink3) the game decides when to ask (no cooldown); each blink is logged
__attribute__((weak)) int dm_overlay_stretch(void) { return 0; }
static _Atomic int g_c3_pic_aspect;   // nx2arm-c3: the shape of the picture on the screen, width / height * 10000 (0 before the first frame)
int dm_c3_pic_aspect(void) { return atomic_load(&g_c3_pic_aspect); }
int dm_c3_aspect(void) __attribute__((weak)), dm_c3_exported(void) __attribute__((weak));   // nx2arm-c3: front_android.c   // front_android.c: the pause menu's Fill screen (settings.txt stretch=, the env.txt DM_VK_STRETCH default)
__attribute__((weak)) int dm_overlay_sharp(void) { return 0; }   // front_android.c: and its Sharpness (settings.txt sharpness=, percent)
__attribute__((weak)) int dm_save_note(char *out, int cap) { if (cap > 0) out[0] = 0; return OVX_IDLE; }   // front_android.c: the save manager's rows
__attribute__((weak)) int dm_save_rows(ov_srow rows[OVM_VIEW_ROWS]) { (void)rows; return 0; }
__attribute__((weak)) int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) { (void)layout; (void)ctl; (void)x; (void)y; *s = 1; return 0; }
__attribute__((weak)) int dm_overlay_custom_ver(void) { return 0; }
__attribute__((weak)) int dm_overlay_hidden(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) int dm_overlay_off(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) float dm_overlay_opacity(void) { return 0.6f; }
__attribute__((weak)) int dm_overlay_layout(void) { return 0; }
__attribute__((weak)) int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) { (void)title; (void)tcap; (void)text; (void)xcap; (void)sel; (void)shift; return 0; }
__attribute__((weak)) int dm_ui_zh(void) { return 0; }
__attribute__((weak)) int dm_ui_it(void) { return 0; }
int dm_c3_suit(void) __attribute__((weak));   // nx2arm-c3: loader.c, the suit's mode
int dm_c3_sw(int bit) __attribute__((weak));   // nx2arm-c3: front_android.c
// The menu UI module (menu/dmui.c, DM_LINUX): the shared ImGui menu (openspec overlay-menu). Weak on
// purpose — the Android build links no dmui yet, and these resolve to 0 there (the menu stays off).
#include "dmui.h"   // menu/dmui.h: dmui_vk_info (platform-neutral, no Vulkan types)
__attribute__((weak)) int dmui_wants_frame(void);
__attribute__((weak)) void dmui_frame(void *cmd, float w, float h);
__attribute__((weak)) void dmui_vk_ensure(const dmui_vk_info *info);
__attribute__((weak)) void dmui_vk_invalidate(void);
static void pace_reset(void); static void ov_fb_drop(void);
extern pthread_mutex_t g_vk_queue_mu;
void dm_perf_window(ANativeWindow *w, double fps);
// Pre-rotation. A landscape window on a panel whose own orientation is portrait (the Retroid Pocket 5: 1080x1920, the window 1920x1080, currentTransform
// ROTATE_90) left the turn to Android's compositor, and its display hardware does not rotate such a layer: SurfaceFlinger composited it on the GPU every
// frame ("CLIENT", "ROT_90" in its layer table) and showed a new frame only every second vsync, 30 fps on screen whatever the game made. With the surface's
// rotation as the swapchain's preTransform the images are in the panel's orientation and the display shows them as they are: the frame is composed as before
// (blit and overlay) into an image in the window's orientation (g_rot.img), and one draw (shaders/rot.*) copies it turned into the swapchain image.
// DM_VK_PRETRANSFORM=0 (at the next swapchain) leaves the turn to the compositor; it needs dynamic rendering, else the compositor turns it as before
static VkSurfaceTransformFlagBitsKHR g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // the swapchain's preTransform
static VkExtent2D g_next;   // the swapchain images' extent: the window's (g_sext), or the panel's orientation when pre-rotated
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkSampler samp; VkPipeline pipe; VkFormat pfmt; } g_rot;
static void rot_drop_image(void) {
    if (g_rot.view) vkDestroyImageView(V.dev, g_rot.view, NULL);
    if (g_rot.img) vkDestroyImage(V.dev, g_rot.img, NULL);
    if (g_rot.mem) vkFreeMemory(V.dev, g_rot.mem, NULL);
    g_rot.view = VK_NULL_HANDLE; g_rot.img = VK_NULL_HANDLE; g_rot.mem = VK_NULL_HANDLE;
}
static void swap_destroy(void) {
    pace_reset();
    present_time_reset();
    if (g_swap) { pthread_mutex_lock(&g_vk_queue_mu); vkQueueWaitIdle(V.q); pthread_mutex_unlock(&g_vk_queue_mu);
                  vk_lsfg_destroy(); ov_fb_drop(); for (uint32_t i = 0; i < g_nsimg; i++) if (g_sview[i]) { vkDestroyImageView(V.dev, g_sview[i], NULL); g_sview[i] = VK_NULL_HANDLE; }
                  for (uint32_t i = 0; i < g_nsimg; i++) { vkDestroySemaphore(V.dev, g_done_sem[i], NULL); g_done_sem[i] = VK_NULL_HANDLE; }
                  vkDestroySwapchainKHR(V.dev, g_swap, NULL); g_swap = VK_NULL_HANDLE; rot_drop_image(); g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; }
#ifdef DM_LINUX
    if (g_surf) { surface_retire(g_surf); g_surf = VK_NULL_HANDLE; }   // made on the window's thread: destroyed there too, a pass later
#else
    if (g_surf) { vkDestroySurfaceKHR(V.inst, g_surf, NULL); g_surf = VK_NULL_HANDLE; }
#endif
}
// The objects of the rotated copy: the pipeline (once per swapchain format) and the image the frame is composed into (the window's size); 0 = not available
static int rot_setup(void) {
    if (!g_rot.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}; VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_rot.dsl);
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_rot.dsl, 1, &pr};
        if (!r) r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_rot.layout);
        if (!r) r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g_rot.pool);
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_rot.pool, 1, &g_rot.dsl};
        if (!r) r = vkAllocateDescriptorSets(V.dev, &ai, &g_rot.set);
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_rot.samp);
        if (r) { VKRED_ONCE(110, "pre-rotation: descriptor set, layout or sampler: %d; the compositor turns the picture", r); return 0; }
    }
    if (g_rot.pfmt != g_sfmt) {
        if (g_rot.pipe) { vkDestroyPipeline(V.dev, g_rot.pipe, NULL); g_rot.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_vert_spv, rot_vert_spv};
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_frag_spv, rot_frag_spv};
        VkResult r = vkCreateShaderModule(V.dev, &vc, NULL, &vm); if (!r) r = vkCreateShaderModule(V.dev, &fc, NULL, &fm);
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_rot.layout, VK_NULL_HANDLE};
        if (!r) r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_rot.pipe);
        vk_pipeline_cache_changed();
        if (vm) vkDestroyShaderModule(V.dev, vm, NULL); if (fm) vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { g_rot.pipe = VK_NULL_HANDLE; VKRED_ONCE(111, "pre-rotation: pipeline for format %d: %d; the compositor turns the picture", g_sfmt, r); return 0; }
        g_rot.pfmt = g_sfmt;
    }
    rot_drop_image();
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, g_sfmt, {g_sext.width, g_sext.height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vkCreateImage(V.dev, &ic, NULL, &g_rot.img);
    VkMemoryRequirements rq = {0}; if (!r) vkGetImageMemoryRequirements(V.dev, g_rot.img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = vkAllocateMemory(V.dev, &ai, NULL, &g_rot.mem);
    if (!r) r = vkBindImageMemory(V.dev, g_rot.img, g_rot.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_rot.img, VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vkCreateImageView(V.dev, &vi, NULL, &g_rot.view);
    if (r) { rot_drop_image(); VKRED_ONCE(112, "pre-rotation: the %ux%u image: %d; the compositor turns the picture", g_sext.width, g_sext.height, r); return 0; }
    VkDescriptorImageInfo ii = {g_rot.samp, g_rot.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_rot.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    return 1;
}
#ifdef DM_LINUX
uint64_t dm_front_vk_px(void);   // front_linux.c: the window's size in pixels, (width << 32) | height, as the SDL main thread last read it

// The window belongs to the SDL main thread (Wayland's display is that thread's): everything that touches it is done there, and the present
// thread only asks. One request at a time through a state word: IDLE -> REQ (the asker) -> ANS (the front thread, once the surface is made) ->
// IDLE (the asker, having taken it). An asker that stops waiting turns REQ into CANCEL: a request cancelled before its answer is published has
// the surface it was making destroyed as soon as it is made, one cancelled after has it destroyed the next time the front thread looks. So the
// request is never reused while a surface of an earlier one may still turn up, and a late surface always dies on the window's thread
enum { SR_IDLE, SR_REQ, SR_ANS, SR_CANCEL };
static _Atomic int g_sreq_state;
static pthread_t g_front_tid; static _Atomic int g_front_tid_known;   // the window's thread, registered before any other thread exists
// The one place a surface is made is on the window's thread: whoever calls this. Registered with a release store before the guest, whose
// present thread asks for surfaces, exists; read with an acquire load, so what a caller sees is either "not registered" (it uses the
// handshake) or a complete registration -- never a half one
void dm_front_vk_window_thread(void) { g_front_tid = pthread_self(); atomic_store(&g_front_tid_known, 1); }
// The one place a surface is made: on the window's thread, which is whoever calls this
static VkSurfaceKHR surface_create(ANativeWindow *w, VkResult *r) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    *r = w && SDL_Vulkan_CreateSurface((SDL_Window *)w, V.inst, NULL, &s) ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
    return s;
}
static struct { ANativeWindow *w; VkInstance inst; VkSurfaceKHR surf; VkResult r; } g_sreq;   // w / inst: the asker, before REQ. surf / r: the front thread, before ANS
// Surfaces the present thread is done with, for the window's thread to destroy a pass later (the mutex is held to push or to take, never while waiting)
#define SR_RETIRE 16
static VkSurfaceKHR g_retire[SR_RETIRE]; static unsigned g_nretire; static pthread_mutex_t g_retire_mu = PTHREAD_MUTEX_INITIALIZER;
static void surface_retire(VkSurfaceKHR s) {
    if (!s) return;
    pthread_mutex_lock(&g_retire_mu);
    if (g_nretire < SR_RETIRE) g_retire[g_nretire++] = s;
    else { vkDestroySurfaceKHR(V.inst, s, NULL); VKRED_ONCE(144, "the retired-surface list was full: one destroyed on the present thread"); }
    pthread_mutex_unlock(&g_retire_mu);
}
void dm_front_tick(void) {   // the SDL main thread, every pass of its event loop (dm/linux/front_linux.c)
    for (unsigned i = 0; i < 8; i++) {
        int st = atomic_load(&g_sreq_state);
        if (st == SR_REQ) {
            VkResult r; VkSurfaceKHR s = surface_create(g_sreq.w, &r);
            g_sreq.surf = s; g_sreq.r = r;
            if (atomic_compare_exchange_strong(&g_sreq_state, &st, SR_ANS)) break;   // published: it is the asker's to take
            // cancelled while it was being made: nobody waits for it
            if (s) surface_retire(s);
            atomic_store(&g_sreq_state, SR_IDLE);
            continue;
        }
        if (st == SR_CANCEL) { if (g_sreq.surf) surface_retire(g_sreq.surf); g_sreq.surf = VK_NULL_HANDLE; atomic_store(&g_sreq_state, SR_IDLE); continue; }
        break;   // IDLE: nothing is asked. ANS: the answer is the asker's, to take or to cancel
    }
    VkSurfaceKHR done[SR_RETIRE]; unsigned n;
    pthread_mutex_lock(&g_retire_mu); n = g_nretire; memcpy(done, g_retire, n * sizeof *done); g_nretire = 0; pthread_mutex_unlock(&g_retire_mu);
    for (unsigned i = 0; i < n; i++) vkDestroySurfaceKHR(V.inst, done[i], NULL);
}
// The asker (the present thread, under g_present_mu -- which the front thread never takes, so waiting here holds nothing it needs)
static int surface_take(int *state) {
    if (*state != SR_ANS) return 0;
    g_surf = g_sreq.surf;
    int ok = g_sreq.r == VK_SUCCESS && g_surf != VK_NULL_HANDLE;
    atomic_store(&g_sreq_state, SR_IDLE);
    if (!ok) { if (g_surf) surface_retire(g_surf); g_surf = VK_NULL_HANDLE; }
    return ok;
}
static int surface_make(ANativeWindow *w) {
    // The window's thread asking for itself (the test card runs on it): made on the spot -- the handshake would wait for itself
    if (atomic_load(&g_front_tid_known) && pthread_equal(pthread_self(), g_front_tid)) {
        VkResult r; g_surf = surface_create(w, &r);
        if (r != VK_SUCCESS || g_surf == VK_NULL_HANDLE) { VKRED_ONCE(145, "the window's surface could not be made: %d", r); g_surf = VK_NULL_HANDLE; return 0; }
        return 1;
    }
    for (int i = 0; i < 1000 && atomic_load(&g_sreq_state) != SR_IDLE; i++) usleep(1000);   // an earlier request closes first
    if (atomic_load(&g_sreq_state) != SR_IDLE) { VKRED_ONCE(142, "the front thread did not close the earlier surface request"); return 0; }
    g_sreq.w = w; g_sreq.inst = V.inst; g_sreq.surf = VK_NULL_HANDLE;
    atomic_store(&g_sreq_state, SR_REQ);
    int st;
    for (int i = 0; i < 1000; i++) {
        st = atomic_load(&g_sreq_state);
        if (surface_take(&st)) return 1;
        if (st != SR_REQ) break;
        usleep(1000);
    }
    st = SR_REQ;
    if (atomic_compare_exchange_strong(&g_sreq_state, &st, SR_CANCEL)) { VKRED_ONCE(141, "the front thread made no surface in a second"); return 0; }
    // the answer landed between the last look and this: taken like any other
    if (surface_take(&st)) return 1;
    if (st == SR_REQ) atomic_store(&g_sreq_state, SR_CANCEL);
    return 0;
}

// DM_VK_TESTCARD=<ms>: the present chain on its own, without the game. The window shows colour bars with a white stripe that grows by a pixel a
// frame -- a still picture is told from a live one -- through the same surface request, swapchain, acquire and present the game's frames go
// through. The SDL main thread drives it from its event loop (dm/linux/front_linux.c), so the window is touched on that thread only.
// Returns 0 when there is no window to present to.
static uint64_t g_tc_next; static uint32_t g_tc_n;
static VkBuffer g_tc_buf; static VkDeviceMemory g_tc_mem; static uint8_t *g_tc_px; static VkDeviceSize g_tc_cap; static int g_tc_coherent;
static VkCommandPool g_tc_pool; static VkCommandBuffer g_tc_cb; static VkSemaphore g_tc_sem; static VkFence g_tc_fence; static int g_tc_res;
static void tc_resources_drop(void) {
    // All that the card owns goes, and every handle with it: the next tc_resources_make makes the whole of it again. A drop that kept a handle
    // (a pool whose objects were destroyed) would have the next make skip that part and use what is gone; one that returned early because nothing
    // was made whole yet (a make that failed half way) would leak what was
    if (V.dev) {
        vkDeviceWaitIdle(V.dev);   // the command buffer's submit is over, and the semaphore's wait with it
        vkDestroyFence(V.dev, g_tc_fence, NULL); vkDestroySemaphore(V.dev, g_tc_sem, NULL);
        vkDestroyCommandPool(V.dev, g_tc_pool, NULL);   // with its command buffer
        vkDestroyBuffer(V.dev, g_tc_buf, NULL); vkFreeMemory(V.dev, g_tc_mem, NULL);   // unmapped with it
    }
    g_tc_fence = VK_NULL_HANDLE; g_tc_sem = VK_NULL_HANDLE; g_tc_pool = VK_NULL_HANDLE; g_tc_cb = VK_NULL_HANDLE;
    g_tc_buf = VK_NULL_HANDLE; g_tc_mem = VK_NULL_HANDLE; g_tc_px = NULL; g_tc_res = 0; g_tc_cap = 0;
}
static int tc_resources_make(void) {
    VkDeviceSize need = (VkDeviceSize)g_sext.width * g_sext.height * 4;
    if (g_tc_res && need <= g_tc_cap) return 1;   // a smaller swapchain fits what is made
    tc_resources_drop();
    // Every structure is initialized field by field: by position, one field too many is dropped without a word and every field after it shifts
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if (vkCreateCommandPool(V.dev, &pi, NULL, &g_tc_pool)) goto fail;
    ai.commandPool = g_tc_pool;
    if (vkAllocateCommandBuffers(V.dev, &ai, &g_tc_cb)) goto fail;
    if (vkCreateSemaphore(V.dev, &si, NULL, &g_tc_sem) || vkCreateFence(V.dev, &fi, NULL, &g_tc_fence)) goto fail;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = need, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &g_tc_buf)) goto fail;
    VkMemoryRequirements mr; memset(&mr, 0, sizeof mr); vkGetBufferMemoryRequirements(V.dev, g_tc_buf, &mr);
    uint32_t mt = ~0u;
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) if ((mr.memoryTypeBits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) { mt = i; break; }
    VKLOG("test card: staging buffer %llu bytes for the %ux%u swapchain (format %d); its memory %llu bytes, type bits %#x",
          (unsigned long long)need, g_sext.width, g_sext.height, g_sfmt, (unsigned long long)mr.size, mr.memoryTypeBits);
    if (!mr.size || mt == ~0u) { VKRED_ONCE(151, "test card: no host-visible memory for the staging buffer (size %llu, type bits %#x)", (unsigned long long)mr.size, mr.memoryTypeBits); goto fail; }
    g_tc_coherent = (V.mem.memoryTypes[mt].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (vkAllocateMemory(V.dev, &mi, NULL, &g_tc_mem) || vkBindBufferMemory(V.dev, g_tc_buf, g_tc_mem, 0) || vkMapMemory(V.dev, g_tc_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g_tc_px)) goto fail;
    VKLOG("test card: staging memory type %u (%s), mapped at %p", mt, g_tc_coherent ? "host coherent" : "host visible, flushed by hand", (void *)g_tc_px);
    g_tc_res = 1; g_tc_cap = need;
    return 1;
fail:
    VKRED_ONCE(152, "test card: its resources could not be made"); tc_resources_drop(); return 0;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to);
const uint8_t *dm_overlay_font(void);   // overlay_theme.c, the Linux overlay stub
// The card's ink, in the swapchain's byte order
typedef struct { uint8_t *px; uint32_t w, h; const uint8_t *c; } tc_ink;
static void tc_put(uint8_t *px, uint32_t w, uint32_t h, int x, int y, const uint8_t *c) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = px + 4 * ((size_t)y * w + x); p[0] = c[0]; p[1] = c[1]; p[2] = c[2]; p[3] = 255;
}
static void tc_plot(void *u, int x, int y) { tc_ink *k = u; tc_put(k->px, k->w, k->h, x, y, k->c); }
static void tc_rect(uint8_t *px, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1, const uint8_t *c) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) tc_put(px, w, h, x, y, c);
}
// One frame into the acquired image and onto the screen: VK_SUCCESS, or the error of what failed. The caller drops the swapchain for any error
static VkResult tc_present(uint32_t idx) {
    VkResult r;
    if ((r = vkWaitForFences(V.dev, 1, &g_tc_fence, 1, UINT64_MAX)) || (r = vkResetFences(V.dev, 1, &g_tc_fence))) return r;   // the device lost surfaces here
    // The picture: eight bars (white, yellow, cyan, green, magenta, red, blue, black); across the middle a bar in dashes of white and black, a
    // pixel longer each frame (a still picture is told from a live one; dashes, to be seen on every bar); and in a box at the top left, in the
    // pixel font, this frame's number and the swapchain's size -- so a screenshot of the screen itself says which frame it shows, and of what size
    static const uint8_t bars[8][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0}, {255, 0, 255}, {255, 0, 0}, {0, 0, 255}, {0, 0, 0}};
    static const uint8_t black[3] = {0, 0, 0}, white[3] = {255, 255, 255};
    uint32_t w = g_sext.width, h = g_sext.height, grow = g_tc_n % w;
    int bgra = g_sfmt == VK_FORMAT_B8G8R8A8_UNORM || g_sfmt == VK_FORMAT_B8G8R8A8_SRGB;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = g_tc_px + 4 * (size_t)y * w;
        int bar = y >= h / 2 && y < h / 2 + 16;
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *c = bars[x * 8 / w];
            if (bar && x < grow) c = x / 16 & 1 ? white : black;
            row[0] = bgra ? c[2] : c[0]; row[1] = c[1]; row[2] = bgra ? c[0] : c[2]; row[3] = 255; row += 4;
        }
    }
    { char s[64]; snprintf(s, sizeof s, "frame %u  %ux%u", g_tc_n + 1, w, h);
      const int sc = w >= 800 ? 4 : 3, x = 16, base = 16 + PF_CAP * sc, tw = pf_width(dm_overlay_font(), s) * sc;
      tc_rect(g_tc_px, w, h, x - 8, 8, x + tw + 8, base + 8, black);
      tc_ink k = {g_tc_px, w, h, white}; pf_draw(dm_overlay_font(), s, x, base, sc, tc_plot, &k); }
    if (!g_tc_coherent) { VkMappedMemoryRange rg = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = g_tc_mem, .offset = 0, .size = VK_WHOLE_SIZE}; vkFlushMappedMemoryRanges(V.dev, 1, &rg); }
    if ((r = vkResetCommandBuffer(g_tc_cb, 0))) return r;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if ((r = vkBeginCommandBuffer(g_tc_cb, &bi))) return r;
    barrier(g_tc_cb, g_simg[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy cp = {.bufferOffset = 0, .bufferRowLength = w, .bufferImageHeight = h,
                            .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1},
                            .imageOffset = {.x = 0, .y = 0, .z = 0}, .imageExtent = {.width = w, .height = h, .depth = 1}};
    vkCmdCopyBufferToImage(g_tc_cb, g_tc_buf, g_simg[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    barrier(g_tc_cb, g_simg[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if ((r = vkEndCommandBuffer(g_tc_cb))) return r;
    // The image is first touched by the copy, a transfer: the acquire is waited on at that stage
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &g_tc_sem, .pWaitDstStageMask = &ws, .commandBufferCount = 1, .pCommandBuffers = &g_tc_cb};
    extern pthread_mutex_t g_vk_queue_mu;
    pthread_mutex_lock(&g_vk_queue_mu);
    r = vkQueueSubmit(V.q, 1, &si, g_tc_fence);
    if (!r) { vkWaitForFences(V.dev, 1, &g_tc_fence, 1, UINT64_MAX);   // the copy is done before the present is asked for
              r = vkQueuePresentKHR(V.q, &(VkPresentInfoKHR){.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1, .pSwapchains = &g_swap, .pImageIndices = &idx}); }
    pthread_mutex_unlock(&g_vk_queue_mu);
    return r;
}
// The acquire's semaphore and the fence, made anew. After an acquire that did not hand out an image, or a submit that did not happen,
// neither's state is something to reason about: a binary semaphore may sit signaled and be waited on signaled at the next submit (an
// error), a fence reset for a submit that never came would leave the next frame waiting for ever. There is no way to set a fence from the
// host, and no way to ask a binary semaphore its state -- made anew costs nothing and cannot be reasoned wrong
static int tc_sem_fence_remake(void) {
    vkDestroySemaphore(V.dev, g_tc_sem, NULL);
    vkDestroyFence(V.dev, g_tc_fence, NULL);
    g_tc_sem = VK_NULL_HANDLE; g_tc_fence = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if (vkCreateSemaphore(V.dev, &si, NULL, &g_tc_sem) || vkCreateFence(V.dev, &fi, NULL, &g_tc_fence)) {
        VKRED_ONCE(154, "test card: its semaphore and fence could not be made again"); return 0;
    }
    return 1;
}
int vk_testcard_step(uint64_t now_ns, int period_ms) {
    if (now_ns < g_tc_next) return 1;
    if (!V.inst) vk_init();   // the instance and the device, on this thread: the test card's own (nothing of the game is loaded)
    if (!V.dev) return 1;
    if (!swap_make()) return dm_front_window() != NULL;   // the surface is asked for here and answered a pass later; minimized: nothing to present
    if (!tc_resources_make()) return 1;
    g_tc_next = now_ns + (uint64_t)(period_ms > 0 ? period_ms : 16) * 1000000ull;
    uint32_t idx; VkResult r = vkAcquireNextImageKHR(V.dev, g_swap, UINT64_MAX, g_tc_sem, VK_NULL_HANDLE, &idx);
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) r = tc_present(idx);
    // SUBOPTIMAL still handed out an image and signaled the semaphore: shown this frame through the ordinary path, which consumes the
    // signal -- the swapchain is made again before the next frame, at the size the compositor has now
    g_tc_n++;
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        if (r == VK_SUBOPTIMAL_KHR) swap_destroy();
        else if (!(g_tc_n % 20)) VKLOG("test card: frame %u presented (vkQueuePresentKHR returned success), swapchain %ux%u format %d", g_tc_n, g_sext.width, g_sext.height, g_sfmt);
        return 1;
    }
    // Nothing of this frame goes to the screen, and what the failed calls left behind is not something to reason about: the swapchain is
    // dropped, and the semaphore and the fence are made anew (above). OUT_OF_DATE from acquire or present is the swapchain's own news, and
    // no error. The device lost is not come back from: the run is ended through the host's orderly stop, with what happened in the log
    if (r == VK_ERROR_DEVICE_LOST) {
        VKRED_ONCE(155, "test card: the device was lost (frame %u): ending the run", g_tc_n);
        dm_host_shutdown("the GPU device was lost");
        return 1;
    }
    if (!tc_sem_fence_remake()) {
        VKRED_ONCE(156, "test card: its semaphore and fence could not be made anew (frame %u): ending the run", g_tc_n);
        dm_host_shutdown("the test card could not recover its semaphore and fence");
        return 1;
    }
    swap_destroy();
    if (r != VK_ERROR_OUT_OF_DATE_KHR) VKRED_ONCE(153, "test card: acquire, submit or present returned %d (frame %u)", r, g_tc_n);
    return 1;
}
#endif
static int swap_make(void) {
    ANativeWindow *w = dm_front_window();
    if (w != g_win) { swap_destroy(); g_win = w; }
    if (!w) return 0;
#ifdef DM_LINUX
    int ww, wh; { uint64_t px = dm_front_vk_px(); ww = (int)(px >> 32); wh = (int)(px & 0xffffffffu); }   // SDL_GetWindowSizeInPixels, as the SDL main thread last read it
    if (g_swap && (ww <= 0 || wh <= 0 || (uint32_t)ww != g_sext.width || (uint32_t)wh != g_sext.height)) swap_destroy();
    if (ww <= 0 || wh <= 0) return 0;   // minimized, or not laid out yet: nothing is presented until the window is back
#else
    int ww = ANativeWindow_getWidth(w), wh = ANativeWindow_getHeight(w);
    if (g_swap && ww > 0 && wh > 0 && ((uint32_t)ww != g_sext.width || (uint32_t)wh != g_sext.height)) swap_destroy();
#endif
    if (g_swap) return 1;
#ifdef DM_LINUX
    if (!surface_make(w)) return 0;   // asked of the SDL main thread: the window (and Wayland's display) is that thread's
#else
    VkAndroidSurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, w};
    if (vkCreateAndroidSurfaceKHR(V.inst, &si, NULL, &g_surf)) return 0;
#endif
    VkSurfaceCapabilitiesKHR caps; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &caps);
    uint32_t nf = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, g_surf, &nf, NULL); VkSurfaceFormatKHR sf[32]; if (nf > 32) nf = 32; vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, g_surf, &nf, sf);
    g_sfmt = sf[0].format; for (uint32_t i = 0; i < nf; i++) if (sf[i].format == VK_FORMAT_R8G8B8A8_UNORM) g_sfmt = sf[i].format;
    for (uint32_t i = 0; i < nf; i++) if (sf[i].format == g_want) g_sfmt = g_want;   // the window texture's sRGB-ness (g_want), so the blit copies its bytes as they are
    if (g_sfmt != g_want) {   // no exact match: take the same gamma in the other channel order before the other gamma
        // (Mesa's xlib WSI — the gamescope FROG bypass — offers no R8G8B8A8_UNORM, only B8G8R8A8_*;
        // falling to its SRGB for a UNORM window texture encoded the blit and washed the picture out).
        // Channel order is the blit's business (it swizzles); the sRGB-ness is what shifts the gamma.
        VkFormat alt = g_want == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_B8G8R8A8_UNORM
                     : g_want == VK_FORMAT_R8G8B8A8_SRGB  ? VK_FORMAT_B8G8R8A8_SRGB
                     : g_want == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_R8G8B8A8_UNORM
                     : g_want == VK_FORMAT_B8G8R8A8_SRGB  ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_UNDEFINED;
        for (uint32_t i = 0; i < nf; i++) if (sf[i].format == alt) g_sfmt = alt;
        if (g_sfmt != alt)   // neither the exact format nor its same-gamma sibling: the other gamma, and the picture shifts
            VKRED_ONCE(95, "the surface offers no format %d for the window texture: its picture is %s", g_want, g_want == VK_FORMAT_R8G8B8A8_SRGB ? "darker" : "lighter");
    }
#ifdef DM_LINUX
    { static VkFormat ui_fmt;   // the menu UI's backend pipeline carries the swapchain's format: a change re-forms it on the next menu frame
      if (ui_fmt && ui_fmt != g_sfmt && dmui_vk_invalidate) dmui_vk_invalidate();
      ui_fmt = g_sfmt; }
#endif
#ifdef DM_LINUX
    // The surface names its size where the window system does (Wayland: the window's size in pixels, and a swapchain of another size is out of
    // date at once); elsewhere the window's, kept inside the surface's bounds
    VkExtent2D e = caps.currentExtent;
    if (e.width == ~0u || e.height == ~0u) {
        e = (VkExtent2D){(uint32_t)ww, (uint32_t)wh};
        if (e.width < caps.minImageExtent.width) e.width = caps.minImageExtent.width;
        if (e.height < caps.minImageExtent.height) e.height = caps.minImageExtent.height;
        if (caps.maxImageExtent.width && e.width > caps.maxImageExtent.width) e.width = caps.maxImageExtent.width;
        if (caps.maxImageExtent.height && e.height > caps.maxImageExtent.height) e.height = caps.maxImageExtent.height;
    }
    if (!e.width || !e.height) { VKRED_ONCE(143, "a %ux%u swapchain is wanted (window %dx%d): nothing to present", e.width, e.height, ww, wh); return 0; }
    g_sext = e;
#else
    g_sext = (VkExtent2D){(uint32_t)ANativeWindow_getWidth(w), (uint32_t)ANativeWindow_getHeight(w)};   // the window as it is now; Android's compositor rotates (identity transform)
    if (!g_sext.width || !g_sext.height) g_sext = caps.currentExtent;
#endif
    uint32_t n = caps.minImageCount < 3 ? 3 : caps.minImageCount; if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount;
    int want = 1; { const char *e = getenv("DM_VK_PRETRANSFORM"); if (e && *e) want = atoi(e) != 0; }
    VkSurfaceTransformFlagBitsKHR turn = (VkSurfaceTransformFlagBitsKHR)(caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR));
    g_pre = want && turn && (caps.supportedTransforms & turn) && V.has_dynrender && rot_setup() ? turn : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    g_next = g_pre == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? g_sext : (VkExtent2D){g_sext.height, g_sext.width};
#ifdef DM_LINUX
    const VkCompositeAlphaFlagBitsKHR calpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;   // Wayland takes INHERIT as written: the image's alpha would be the window's, and a picture drawn with alpha 0 would vanish
#else
    const VkCompositeAlphaFlagBitsKHR calpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
#endif
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, g_surf, n, g_sfmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, g_next, 1,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, g_pre,
        calpha, VK_PRESENT_MODE_FIFO_KHR, 1, VK_NULL_HANDLE};
    VkResult r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &g_swap);
    if (r) { VKLOG("[RED] swapchain creation failed: %d", r); swap_destroy(); return 0; }
    g_nsimg = 8; vkGetSwapchainImagesKHR(V.dev, g_swap, &g_nsimg, g_simg);
    VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    // A present's wait may outlive the submit fence. Reacquiring the same image releases its semaphore.
    for (uint32_t i = 0; i < g_nsimg; i++) { VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_simg[i], VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VKCHK(vkCreateImageView(V.dev, &vi, NULL, &g_sview[i]));
        VKCHK(vkCreateSemaphore(V.dev, &sem, NULL, &g_done_sem[i])); }
    if (!g_ppool) {
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf}; VKCHK(vkCreateCommandPool(V.dev, &pci, NULL, &g_ppool));
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_ppool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 8}; VKCHK(vkAllocateCommandBuffers(V.dev, &ai, g_pcb));
        for (int i = 0; i < 8; i++) {
            VKCHK(vkCreateSemaphore(V.dev, &sem, NULL, &g_acq[i]));
            VkFenceCreateInfo f = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT}; VKCHK(vkCreateFence(V.dev, &f, NULL, &g_pfence[i]));
        }
    }
    if (g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) VKLOG("swapchain %ux%u format %d, %u images, pre-rotated (transform %#x; the window %ux%u)", g_next.width, g_next.height, g_sfmt, g_nsimg, (unsigned)g_pre, g_sext.width, g_sext.height);
    else VKLOG("swapchain %ux%u format %d, %u images%s", g_sext.width, g_sext.height, g_sfmt, g_nsimg, turn ? " (the compositor turns the picture)" : "");
    return 1;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// ---- the on-screen gamepad: rasterized on the CPU once per window size (half resolution), blended over each frame ----
// The texture is the static layer (w x h), a strip of sprites under it (sh rows) and the pause menu's panel under that (pw x ph). The sprites: each stick's
// knob, drawn every frame where the finger holds it; the menu button, drawn on its own at OV_MENU_ALPHA whether the gamepad is shown or not; a white disc, the
// glow over a pressed round button (a wider one glows in its own shape); a black block, the dimming behind the menu. sp: each sprite in the strip (centre x, y,
// half width and height, texels; 0 = none). The panel is rasterized again whenever the menu's state (dm_menu_state) changes. Under the panel, the frame rate
// counter's characters (OV_FPS_CHARS, gh rows: one cell each), from which the counter is put together on every present, so a changing number needs no upload.
// With a theme in the APK (overlay_theme.c), the gamepad is its sprites instead: an atlas per layout in a texture of its own (g_tt), uploaded once, every
// control drawn from it on each present; the procedural layer is then only the menu's panel, the dimming and the counter.
enum { SP_DISC = OV_N, SP_BLACK, SP_WHITE, SP_ACCENT, SP_GREEN, SP_AMBER, SP_RED, SP_GREY, SP_GDISC, SP_RING, SP_KEY, SP_RDISC, SP_GLOW, SP_RY, SP_RV, SP_RG, SP_VIOLET, SP_MINT, SP_BLUE, SP_EYE, SP_FRING, SP_BULLET, SP_CHEVL, SP_CHEVR, SP_XPC, SP_XPG, SP_GLOWR, SP_KEYG, SP_KEYR, SP_KEYF, SP_XPW, SP_EYEW, SP_EYEC, SP_CAP, SP_PALE, SP_ORANGE, SP_SIGHT, SP_SIGHTM, SP_SIGHTR, SP_AIMC, SP_AIMN, SP_SDCAP, SP_SDBLK, SP_SQCAP, SP_SQRIM, SP_SQRIMR, SP_CHVUW, SP_CHVUM, SP_CHVDW, SP_CHVDB, SP_SLID, SP_LBL0, SP_LBL1, SP_LBL2, SP_TLCAP, SP_TLBLK, SP_TLRED, SP_TLRIM, SP_TLRIMM, SP_TLRIMR, SP_TLUP, SP_TLDN, SP_HXA, SP_HXB, SP_HXX, SP_HXY, SP_CAR0, SP_PILL = SP_CAR0 + C3_CAR_N, SP_PILLR, SP_PART1, SP_PART6 = SP_PART1 + 5, SP_AIMT, SP_N };   // (SP_RY/RV/RG: nx2arm-c3, the gear's half-moon: yellow, violet, green rings)   // (SP_RING: nx2arm-c3, the USE button as a white circle)   // (SP_GDISC: patch-c3hint6, the green halo)   // (black, white, accent: solid blocks, the dimming and the layout editor's frames; green, amber, red, grey: the frame-time graph's bars and target line)
#define OV_FPS_CHARS "0123456789 FPS-CBATOURNIQM.()DELGVYWX渲染显示提交"   /* (patch-c3hub1: X, for NX2ARM) */   // (the temperature rows: "SOC 52C", "BAT 38C"; the driver row: "TURNIP 27.0.0", "QCOM 512.676.53", "NVIDIA ...", "ID 1AB2 ...")
int dm_overlay_gone(int layout, int ctl) __attribute__((weak));   // (patch-c3gone1) front_android.c
int dm_c3_film_kind(void) __attribute__((weak));   // (patch-c3load1) loader.c
int dm_c3_y_skip(void) __attribute__((weak));   // (patch-c3load3) loader.c
int dm_c3_wheel_items(int *out) __attribute__((weak)); static int ov_c3_wheel_list(int *ci);   // (patch-c3wsel1, below)
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkSampler samp; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkPipeline pipe; VkFormat pfmt; uint32_t w, h, sh, pw, ph, gh, gs, gl, cpr, pad; int fk; VkBuffer up; VkDeviceMemory upm; uint8_t *px, *map; uint64_t panel; int uploaded, lay, cver; float sp[SP_N][4];
                VkRenderPass rp; VkFramebuffer fb[8]; VkImageView fbview[8]; VkExtent2D fbext[8]; } g_ov;
static struct { const ov_theme *t; VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSet set; VkBuffer up; VkDeviceMemory upm; uint32_t upk; int ready; } g_tt[2];   // per layout
// Without dynamic rendering (a Vulkan 1.1 / 1.2 device, V.has_dynrender) the overlay draws in a render pass object over the swapchain image: one pass for the swapchain's
// format (load and store, the image already in COLOR_ATTACHMENT_OPTIMAL), and a framebuffer per swapchain image, made again when its view or the extent changes
static VkRenderPass ov_rp(void) {
    static VkFormat fmt; if (g_ov.rp && fmt == g_sfmt) return g_ov.rp;
    if (g_ov.rp) { vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the swapchain's format changed (g_want); swap_destroy dropped its framebuffers
    fmt = g_sfmt;
    VkAttachmentDescription a = {0, g_sfmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference r = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &r, NULL, NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &a, 1, &sp, 0, NULL};
    if (vkCreateRenderPass(V.dev, &ci, NULL, &g_ov.rp)) { VKRED_ONCE(93, "overlay render pass failed"); g_ov.rp = VK_NULL_HANDLE; }
    return g_ov.rp;
}
// every overlay framebuffer goes with the views or the pass it was made for: a view handle made again later may have the same value (ov_fb would take it for its own)
static void ov_fb_drop(void) { for (int i = 0; i < 8; i++) { if (g_ov.fb[i]) vkDestroyFramebuffer(V.dev, g_ov.fb[i], NULL); g_ov.fb[i] = VK_NULL_HANDLE; g_ov.fbview[i] = VK_NULL_HANDLE; g_ov.fbext[i] = (VkExtent2D){0, 0}; } }
static VkFramebuffer ov_fb(uint32_t idx) {
    if (idx >= 8 || !ov_rp()) return VK_NULL_HANDLE;
    if (g_ov.fb[idx] && g_ov.fbview[idx] == g_sview[idx] && g_ov.fbext[idx].width == g_sext.width && g_ov.fbext[idx].height == g_sext.height) return g_ov.fb[idx];
    if (g_ov.fb[idx]) vkDestroyFramebuffer(V.dev, g_ov.fb[idx], NULL);   // (swap_destroy drops them all with the views; here only an extent change)
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g_ov.rp, 1, &g_sview[idx], g_sext.width, g_sext.height, 1};
    if (vkCreateFramebuffer(V.dev, &ci, NULL, &g_ov.fb[idx])) { VKRED_ONCE(94, "overlay framebuffer failed"); g_ov.fb[idx] = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    g_ov.fbview[idx] = g_sview[idx]; g_ov.fbext[idx] = g_sext;
    return g_ov.fb[idx];
}
// The frame-time graph's samples: the monotonic time (ns) of each shown present, in a ring of 128 (the graph draws the last 120 intervals). One writer, the thread that
// presents (fg_note, from mtl_present / vk_present_vkimg: one path or the other, never both at once): it stores the time, then the head with release; the overlay
// (the presenting thread of the window) loads the head with acquire and copies the times it needs, no lock and no allocation
#define FG_N 120
static _Atomic uint64_t g_fg_ts[128], g_fg_head;
static _Atomic int g_fg_on;   // the graph row is shown (vk_present_vkimg sets it for each present): no clock read or stores while it is not (its history clears after 2 s anyway)
static void fg_note(void) {
    if (!atomic_load_explicit(&g_fg_on, memory_order_relaxed)) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t h = atomic_load_explicit(&g_fg_head, memory_order_relaxed);
    atomic_store_explicit(&g_fg_ts[h & 127], (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, memory_order_relaxed);
    atomic_store_explicit(&g_fg_head, h + 1, memory_order_release);
}
static _Atomic uint64_t g_fps_frames;   // the game's frames shown (mtl_present), which the counter counts
static uint64_t g_fg_sample_ns;
static uint64_t g_fg_sample_real, g_fg_sample_generated;
static int ov_round(const ov_ctl *c) { return c->w == c->h; }
static const char *const C3H_NAME[3] = {"CRYSIS", "NANOSUIT", "NX2ARM"};   // the gear's row: + the game's menu, - the suit's, nx2Arm's (ov_c3_hub_draw)
static const char *const C3P_NAME[6] = {"SIGHT", "BARREL", "UNDER", "AMMO", "ARROWS", "POWER"};   // (c3parti1) the weapon menu's keys: what each changes (loader.c dm_c3_wm_part)
#define C3P_CAP 0.038f   // their capital, in heights of the raster (half the window)
#define C3H_CAP 0.0148f   // (c3menutasti1) their names' capital, in window heights, as baked into the strip
#define C3T_K 1.615f    // (c3unico4) the one jump / crouch key: how much taller than wide (front_android.c c3_hit_shape has the same)
#define C3T_LINE 0.12f  // its line, in half heights under the middle
static float ui_width(const char *t, float cap, float track);
static uint32_t ov_layout_sprites(uint32_t w, uint32_t h) {   // places the sprites, returns the strip's height
    // in rows under the gamepad: a sprite that does not fit in w starts a new row (large controls, or the layout editor's, on a narrow raster would otherwise put the
    // last sprites, the graph's colour blocks among them, past the texture's edge, where the clamp-to-edge sampler gives transparent texels); each row is as tall as its tallest sprite
    float x = 4, top = (float)h, mr = 0, disc = 0, b[4]; int row[SP_N], nrow = 0; float rmr[SP_N] = {0};
    for (int i = 0; i < OV_N; i++) { ov_box(&OV_CTLS[i], (float)w, (float)h, b); if (OV_CTLS[i].kind == OV_BUTTON && ov_round(&OV_CTLS[i]) && b[2] > disc) disc = b[2]; }
    for (int i = 0; i < SP_N; i++) {
        const ov_ctl *c = i < OV_N ? &OV_CTLS[i] : NULL; float hw = 0, hh = 0;
        if (!c) hw = hh = i == SP_DISC || i == SP_GDISC || i == SP_RING || i == SP_KEY || i == SP_RDISC || i == SP_GLOW || i == SP_RY || i == SP_RV || i == SP_RG || (i >= SP_EYE && i <= SP_EYEC) || i >= SP_SIGHT ? disc : 6;
        if (i >= SP_HXA && i <= SP_HXY) hw = hh = 6;   // (c3esa1)
        if (i >= SP_LBL0 && i <= SP_LBL2) { float cp = h * C3H_CAP; hw = ceilf(ui_width(C3H_NAME[i - SP_LBL0], cp, cp * 0.08f) / 2 + 4); hh = ceilf(cp * 0.5f + 5); }   // (c3menutasti1)
        if (i >= SP_TLCAP && i <= SP_TLDN) { hw = disc * 0.95f; hh = hw * C3T_K; }   // (c3unico4)
        if (i >= SP_PART1 && i <= SP_PART6) { float cp = h * C3P_CAP; hw = ceilf(ui_width(C3P_NAME[i - SP_PART1], cp, cp * 0.06f) / 2 + 4); hh = ceilf(cp * 0.5f + 5); }   // (c3parti1)
        if (i == SP_PILL || i == SP_PILLR) { hw = roundf((float)h * 0.115f); hh = roundf((float)h * 0.049f); }   // (c3pill1) as sharp as the window (the raster is half of it)
        if (c) { ov_box(c, (float)w, (float)h, b);
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) hw = hh = b[2] * OV_KNOB;
            else if (c->kind == OV_MENU || (c->kind == OV_BUTTON && !ov_round(c))) { hw = b[2]; hh = b[3]; } }   // a wider button's glow is its own shape
        g_ov.sp[i][2] = hw; g_ov.sp[i][3] = hh; row[i] = nrow; if (!hw) continue;
        if (x > 4 && x + 2 * hw + 6 > (float)w) { x = 4; nrow++; row[i] = nrow; }   // (a sprite wider than the raster alone in its row: clipped as before)
        g_ov.sp[i][0] = x + hw + 2; x += 2 * hw + 8; if (hh > rmr[nrow]) rmr[nrow] = hh;
    }
    float ry[SP_N]; for (int r = 0; r <= nrow; r++) { ry[r] = top; top += 2 * rmr[r] + 8; mr += 2 * rmr[r] + 8; }
    for (int i = 0; i < SP_N; i++) g_ov.sp[i][1] = ry[row[i]] + rmr[row[i]] + 4;
    return (uint32_t)mr;
}
static void ov_plot(uint8_t *px, uint32_t w, uint32_t h, int x, int y, uint8_t a, uint8_t v) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = px + 4 * ((size_t)y * w + (size_t)x); if (p[3] >= a) return;
    p[0] = p[1] = p[2] = v; p[3] = a;
}
static void ov_circle(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, float r, float ring) {
    for (int y = (int)(cy - r - 2); y <= (int)(cy + r + 2); y++) for (int x = (int)(cx - r - 2); x <= (int)(cx + r + 2); x++) {
        float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
        if (d <= r && d >= r - ring) ov_plot(px, w, h, x, y, 150, 255);   // the ring
        else if (d < r - ring) ov_plot(px, w, h, x, y, 50, 30);           // a dark, see-through inside
    }
}
static void ov_box_ring(uint8_t *px, uint32_t w, uint32_t h, const ov_ctl *c, const float b[4], float ring) {   // ov_circle for any control's shape (b: ov_box)
    for (int y = (int)(b[1] - b[3] - 2); y <= (int)(b[1] + b[3] + 2); y++) for (int x = (int)(b[0] - b[2] - 2); x <= (int)(b[0] + b[2] + 2); x++) {
        float d = ov_sdf(c, b, x - b[0], y - b[1]);
        if (d <= 0 && d >= -ring) ov_plot(px, w, h, x, y, 150, 255);
        else if (d < -ring) ov_plot(px, w, h, x, y, 50, 30);
    }
}
const uint8_t *dm_overlay_font(void);   // overlay_theme.c
typedef struct { uint8_t *px; uint32_t w, h; } ov_plain;
static void ov_text_plot(void *u, int x, int y) { const ov_plain *o = u; ov_plot(o->px, o->w, o->h, x, y, 220, 255); }
static void ov_text(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, const char *s, int scale) {
    const uint8_t *f = dm_overlay_font(); ov_plain o = {px, w, h};
    pf_draw(f, s, (int)(cx - pf_width(f, s) * scale / 2.0f), (int)(cy + PF_CAP * scale / 2.0f), scale, ov_text_plot, &o);
}
// colour drawing for the menu button and the panel: straight alpha, "over" blending, shapes antialiased by their distance
typedef struct { uint8_t *px; uint32_t stride, x0, y0, w, h; } ov_canvas;   // a w x h window of rows `stride` texels wide, at (x0, y0)
static void cv_blend(const ov_canvas *cv, int x, int y, const uint8_t c[4], float cov) {
    if (x < 0 || y < 0 || (uint32_t)x >= cv->w || (uint32_t)y >= cv->h || cov <= 0) return;
    uint8_t *p = cv->px + 4 * ((size_t)(cv->y0 + y) * cv->stride + cv->x0 + x);
    float a = c[3] / 255.0f * (cov > 1 ? 1 : cov), da = p[3] / 255.0f, oa = a + da * (1 - a);
    if (oa <= 0) return;
    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((c[k] * a + p[k] * da * (1 - a)) / oa + 0.5f);
    p[3] = (uint8_t)(oa * 255 + 0.5f);
}
static void cv_rrect(const ov_canvas *cv, float x0, float y0, float x1, float y1, float rad, const uint8_t c[4]) {   // a filled rounded rectangle
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - rad, hy = (y1 - y0) / 2 - rad;
    for (int y = (int)y0 - 1; y <= (int)y1 + 1; y++) for (int x = (int)x0 - 1; x <= (int)x1 + 1; x++) {
        float qx = fabsf(x + 0.5f - cx) - hx, qy = fabsf(y + 0.5f - cy) - hy, ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
        float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - rad;
        cv_blend(cv, x, y, c, 0.5f - d);
    }
}
static void cv_disc(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4]) { cv_rrect(cv, cx - r, cy - r, cx + r, cy + r, r, c); }
static void cv_box(const ov_canvas *cv, const ov_ctl *c, const float b[4], float inset, const uint8_t col[4]) {   // a control's shape filled (b: ov_box), inset texels in
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++)
        cv_blend(cv, x, y, col, 0.5f - (ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]) + inset));
}
static void cv_ring(const ov_canvas *cv, float cx, float cy, float r, float t, const uint8_t c[4]) {
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
        cv_blend(cv, x, y, c, fminf(0.5f - (d - r), 0.5f + (d - (r - t))));
    }
}
static void cv_eye(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4], int ringed) {   // (c3nano1) ringed 0: the eye alone, its strokes a little thicker
    float th = ringed ? 1.f : 1.25f;   // (c3occhio3) the cloak's key: a crossed eye in a ring, smooth (it was made of square blocks)
    float a = r * 0.66f, b = r * 0.37f, R = (a * a + b * b) / (2 * b), k = R - b, t = r * 0.029f * th;   // the lids: two arcs of radius R meeting at +-a; t half their stroke
    float ir = r * 0.170f, bx = r * 0.48f, bt = r * 0.031f * th, gap = r * 0.060f;   // the iris; the bar's half length on each axis, its half stroke, the clear strip beside it
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float px = x + 0.5f - cx, py = y + 0.5f - cy, ax = fabsf(px), ay = fabsf(py), l = sqrtf(px * px + py * py);
        float ring = fabsf(l - r * 0.950f) - r * 0.024f;
        float lid = (ax - a) * k > ay * a ? sqrtf((ax - a) * (ax - a) + ay * ay) : fabsf(sqrtf(ax * ax + (ay + k) * (ay + k)) - R); lid -= t;
        float iris = l - ir;
        float u = (px - py) * 0.70710678f, v = fabsf((px + py) * 0.70710678f), m = fmaxf(fabsf(u) - bx * 1.41421356f, 0), bar = sqrtf(m * m + v * v) - bt;
        float eye = fmaxf(fminf(lid, iris), gap - bar), d = fminf(eye, bar); if (ringed) d = fminf(ring, d);
        cv_blend(cv, x, y, c, 0.5f - d);
    }
}
// (c3lisce1) the fire's ring and bullet, the swipe's chevrons, the explosives' key: smooth, as the eye (they were made of square blocks). Everything in units of r
static float cv_seg(float px, float py, float ax, float ay, float bx, float by) {   // the distance from a segment
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay, k = (wx * vx + wy * vy) / (vx * vx + vy * vy); k = k < 0 ? 0 : k > 1 ? 1 : k;
    return sqrtf((wx - k * vx) * (wx - k * vx) + (wy - k * vy) * (wy - k * vy));
}
static float cv_rbox(float px, float py, float hx, float hy, float rad) {   // from a rounded box round 0, 0 (negative inside)
    float qx = fabsf(px) - hx + rad, qy = fabsf(py) - hy + rad;
    return sqrtf(fmaxf(qx, 0) * fmaxf(qx, 0) + fmaxf(qy, 0) * fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - rad;
}
static void cv_square(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4], float rim) {   // (c3occhio6) the Colour look's key: a rounded square of half side r (phone.png's cap); rim > 0: its edge alone, that wide
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float d = cv_rbox(x + 0.5f - cx, y + 0.5f - cy, r, r, r * 0.26f); cv_blend(cv, x, y, c, rim > 0 ? fminf(0.5f - d, 0.5f + d + rim) : 0.5f - d); }
}
static void cv_tall(const ov_canvas *cv, float cx, float cy, float hx, float hy, const uint8_t c[4], float rim, int part, float line) {   // (c3unico4) the one jump / crouch key, rounded in both looks: part 0 the whole (rim > 0: its edge alone), 1 over the line, 2 under it
    for (int y = (int)(cy - hy) - 1; y <= (int)(cy + hy) + 1; y++) for (int x = (int)(cx - hx) - 1; x <= (int)(cx + hx) + 1; x++) {
        float py = y + 0.5f - cy, d = cv_rbox(x + 0.5f - cx, py, hx, hy, hx * 0.26f); if (part) d = fmaxf(d, part == 1 ? py - line * hy : line * hy - py);
        cv_blend(cv, x, y, c, rim > 0 ? fminf(0.5f - d, 0.5f + d + rim) : 0.5f - d); }
}
static void cv_chev(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4], int up) {   // (c3salto1) one chevron of the jump / crouch key, smooth, its ends cut upright (the prompts' picture too: devtools/c3_jump_icon.py)
    float k = 0.52f / 0.9f, n = sqrtf(1.f + k * k);
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float px = fabsf(x + 0.5f - cx) / r, py = (y + 0.5f - cy) / r * (up ? 1.f : -1.f);
        cv_blend(cv, x, y, c, 0.5f - fmaxf(fabsf(py - (px * k - 0.26f)) / n - 0.125f, px - 0.9f) * r); }
}
static void cv_sliders(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4]) {   // (c3menutasti1) nx2Arm's menu: three sliders
    static const float K[3][2] = {{-0.62f, 0.38f}, {0, -0.40f}, {0.62f, 0.22f}};
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float px = (x + 0.5f - cx) / r, py = (y + 0.5f - cy) / r, d = 9;
        for (int k = 0; k < 3; k++) { float l = hypotf(px - K[k][1], py - K[k][0]); d = fminf(d, fmaxf(cv_seg(px, py, -0.88f, K[k][0], 0.88f, K[k][0]) - 0.075f, 0.25f - l)); d = fminf(d, fabsf(l - 0.18f) - 0.07f); }
        cv_blend(cv, x, y, c, 0.5f - d * r); }
}
static float cv_key(float px, float py, float R) {   // (c3nano3) the Nanosuit look's key: the distance from a square of half side R with its top right and bottom left corners cut, as the game's own HUD panels (negative inside)
    return fmaxf(fmaxf(fabsf(px), fabsf(py)) - R, fabsf(px - py) * 0.70710678f - R * 1.151f);
}
static float cv_poly(float px, float py, const float (*v)[2], int n) {   // the distance from a polygon (negative inside)
    float d = 1e9f; int in = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) { d = fminf(d, cv_seg(px, py, v[j][0], v[j][1], v[i][0], v[i][1]));
        if ((v[i][1] > py) != (v[j][1] > py) && px < (v[j][0] - v[i][0]) * (py - v[i][1]) / (v[j][1] - v[i][1]) + v[i][0]) in = !in; }
    return in ? -d : d;
}
// (c3esplo2) the explosives' key (grenades, C4, JAW): a rocket launcher (c) over a block of C4 (c2), a clear line round the launcher and a soft shadow round both. One key,
// one picture: the two small ones with a line between read as two functions. devtools/c3_expl_icon.py draws the same picture for the game's prompt
static void cv_expl(const ov_canvas *cv, int x, int y, float px, float py, float r, const uint8_t c[4], const uint8_t c2[4]) {
    static const float U = 1 / 92.f, tube[4][2] = {{-50, -9}, {34, -9}, {34, 9}, {-50, 9}}, rear[4][2] = {{-58, -15}, {-48, -9}, {-48, 9}, {-58, 15}}, head[5][2] = {{38, -12}, {50, -7}, {62, 0}, {50, 7}, {38, 12}},
        grip[4][2] = {{-6, 12}, {6, 12}, {2, 32}, {-10, 32}}, grip2[4][2] = {{16, 12}, {25, 12}, {22, 26}, {13, 26}}, sight[4][2] = {{-2, -20}, {18, -20}, {18, -12}, {-2, -12}};
    static const uint8_t dark[4] = {0, 0, 0, 255};
    float X = px * 92, Y = py * 92, qx = X + 2, qy = Y + 26, lx = qx * 0.92718f - qy * 0.37461f, ly = qx * 0.37461f + qy * 0.92718f;   // the launcher, 22 degrees up
    float jaw = fminf(fminf(fminf(cv_poly(lx, ly, tube, 4), cv_poly(lx, ly, rear, 4)), fminf(cv_poly(lx, ly, head, 5), cv_poly(lx, ly, sight, 4))), fminf(cv_poly(lx, ly, grip, 4), cv_poly(lx, ly, grip2, 4)));
    float bx = (X - 4) / 0.84f, by = (Y - 21) / 0.84f, l = sqrtf(bx * bx + (by - 3) * (by - 3)), st = 1e9f;   // three sticks, a round charge in front
    for (int k = 0; k < 3; k++) st = fminf(st, cv_rbox(bx, by + 20.5f - 24 * k, 50, 9.5f, 5));
    float ch = fminf(fminf(fmaxf(st, 27 - l), fmaxf(l - 20, 9 - l)), l - 4) * 0.84f; int blk = c[0] < 60; ch = fmaxf(ch, (blk ? 5.2f : 3.0f) - jaw);   // (c3nero1) the user: a black launcher; a thin light line round it, or it is lost on the key's dark ground
    float sh = 1 - fmaxf(fminf(jaw, ch), 0) / 9.f; if (sh > 0) cv_blend(cv, x, y, dark, 0.55f * sh * sh);
    cv_blend(cv, x, y, c2, 0.5f - ch * U * r); if (blk) { static const uint8_t rim[4] = {222, 228, 230, 255}; cv_blend(cv, x, y, rim, 0.5f - (jaw - 2.6f) * U * r); } cv_blend(cv, x, y, c, 0.5f - jaw * U * r);
}
static void cv_expl_slim(const ov_canvas *cv, int x, int y, float px, float py, float r, const uint8_t c[4]) {   // the Nanosuit look's: a slim launcher, the C4 as an outline. devtools/c3_expl_icon.py draws the same for the prompt
    static const float tube[4][2] = {{-52, -5}, {38, -5}, {38, 5}, {-52, 5}}, rear[4][2] = {{-60, -10}, {-50, -5}, {-50, 5}, {-60, 10}}, head[5][2] = {{40, -8}, {50, -5}, {62, 0}, {50, 5}, {40, 8}},
        grip[4][2] = {{-4, 8}, {3, 8}, {0, 24}, {-7, 24}}, sight[4][2] = {{0, -13}, {16, -13}, {16, -8}, {0, -8}};
    float X = px * 92, Y = py * 92, qx = X + 2, qy = Y + 26, lx = qx * 0.92718f - qy * 0.37461f, ly = qx * 0.37461f + qy * 0.92718f;   // 22 degrees up
    float jaw = fminf(fminf(fminf(cv_poly(lx, ly, tube, 4), cv_poly(lx, ly, rear, 4)), fminf(cv_poly(lx, ly, head, 5), cv_poly(lx, ly, sight, 4))), cv_poly(lx, ly, grip, 4));
    float bx = X - 4, by = Y - 21, l = hypotf(bx, by - 2.5f), box = cv_rbox(bx, by - 2.9f, 42, 28.1f, 7), in = fmaxf(fminf(fabsf(by + 6.7f), fabsf(by - 12.6f)) - 1.6f, box);
    float ch = fminf(fmaxf(fminf(fmaxf(box, -box - 4.6f), in), 17.6f - l), fminf(fabsf(l - 12.f) - 2.3f, l - 3.4f)); ch = fmaxf(ch, 3.4f - jaw);   // a clear line round the launcher
    static const uint8_t dark[4] = {8, 14, 15, 255}; float d = fminf(jaw, ch), o = fminf(1.f, fmaxf(0.f, (3.6f - d) / 2.4f)); cv_blend(cv, x, y, dark, 0.72f * o * o * (3 - 2 * o));   // the thin dark line of the other pictures (devtools/c3_glyph_outline.py)
    cv_blend(cv, x, y, c, 0.5f - d / 92.f * r);
}
static void cv_sight(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4], int thin) {   // thin: the Nanosuit look's, as slim as its keys' edges
    float aw = thin ? 0.0165f : 0.0272f, mw = thin ? 0.0150f : 0.0231f;   // (c3storto2) the fire key's sight as one picture (drawn line by line it was a thousand small blocks on every frame): four arcs, a mark in each gap, a faint ring inside. r is 1.10 of the arcs' radius
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float px = (x + 0.5f - cx) / r * 1.10f, py = (y + 0.5f - cy) / r * 1.10f, l = sqrtf(px * px + py * py), u = fmaxf(fabsf(px), fabsf(py)), v = fminf(fabsf(px), fabsf(py)), k = r / 1.10f;
        float arc = l > 0 && v >= l * 0.2079f ? fabsf(l - 1.f) - aw : hypotf(u - 0.9781f, v - 0.2079f) - aw, mark = fmaxf(fabsf(u - 0.99f) - 0.10f, v - mw), in = fabsf(l - 0.85f) - 0.0102f;
        cv_blend(cv, x, y, c, 0.36f * fminf(1.f, fmaxf(0.f, 0.5f - in * k))); cv_blend(cv, x, y, c, 0.5f - fminf(arc, mark) * k);
    }
}
enum { CVS_FRING, CVS_BULLET, CVS_CHEVL, CVS_CHEVR, CVS_XP, CVS_KEYR, CVS_KEYF };
static void cv_shape(const ov_canvas *cv, float cx, float cy, float r, int what, const uint8_t c[4], const uint8_t c2[4]) {
    static const uint8_t grey[4] = {120, 140, 160, 255};
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float px = (x + 0.5f - cx) / r, py = (y + 0.5f - cy) / r, d;
        if (what == CVS_KEYR) {   // its edge, and outside it a thin dark line that fades (c2): the edge stays clear on a bright scene
            float k = cv_key(px, py, 0.88f); if (k > -0.01f && k < 0.09f) cv_blend(cv, x, y, c2, 0.42f * (1 - fmaxf(k, 0) / 0.09f));
            d = fabsf(k + 0.014f) - 0.014f;
        } else if (what == CVS_KEYF) {   // its ground, shaded from top to bottom as the sheet's keys (devtools/c3_key_style.py)
            float q = fmaxf(0.f, fminf(1.f, (py + 0.88f) / 1.76f)); uint8_t sh[4] = {(uint8_t)(52 - 36 * q), (uint8_t)(70 - 43 * q), (uint8_t)(72 - 43 * q), 255};
            static const uint8_t ln[4] = {34, 56, 54, 255}; float kd = cv_key(px, py, 0.88f); cv_blend(cv, x, y, sh, 0.5f - kd * r);
            cv_blend(cv, x, y, ln, 0.8f * fminf(1.f, fmaxf(0.f, 0.5f - (fabsf(kd + 0.057f) - 0.0245f) * r))); continue;   // the darker line inside its edge (devtools/c3_key_inner.py)
        }
        else if (what == CVS_FRING) d = fabsf(sqrtf(px * px + py * py) - 0.96f) - 0.027f;
        else if (what == CVS_BULLET) {   // the case, a clear line, the pointed tip (two arcs meeting at the top)
            float qx = (py - px) * 0.70710678f, qy = (px + py) * 0.70710678f;   // (c3storto1) leaning, the tip up left as the arrow heads; the prompts' picture too: devtools/c3_bullet_icon.py
            float body = cv_rbox(qx, qy - 0.19f, 0.135f, 0.23f, 0.025f), ax = fabsf(qx), ty = qy + 0.09f;
            float tip = fmaxf(sqrtf((ax + 0.355f) * (ax + 0.355f) + ty * ty) - 0.49f, ty); d = fminf(body, tip);
        } else if (what == CVS_CHEVL || what == CVS_CHEVR) { float qx = what == CVS_CHEVL ? px : -px; d = cv_seg(qx, fabsf(py), -0.42f, 0, 0.42f, 0.84f) - 0.085f; }
        else { if (c[0] == 255) cv_expl_slim(cv, x, y, px, py, r, c); else cv_expl(cv, x, y, px, py, r, c, c2); continue; }
        cv_blend(cv, x, y, c, 0.5f - d * r);
    }
}
typedef struct { char t; int n; float v[24]; } car_prim;
static int cv_car_read(const char *p, car_prim *o, int max) {   // (c3auto) a picture of c3_car_icons.h
    int k = 0; while (*p && k < max) { car_prim *q = &o[k++]; memset(q, 0, sizeof *q); q->t = *p++;
        while (*p && *p != ';') { char *e; float f = strtof(p, &e); if (e != p) { if (q->n < 24) q->v[q->n++] = f; p = e; } else p++; }
        if (*p == ';') p++; }
    return k;
}
static float cv_car_d(const car_prim *o, int k, float X, float Y) {   // the distance from it, in its pixels
    float d = 1e9f; for (; k > 0; k--, o++) { const float *v = o->v; float q = 1e9f;
        if (o->t == 'P') q = cv_poly(X, Y, (const float (*)[2])v, o->n / 2);
        else if (o->t == 'S') q = cv_seg(X, Y, v[0], v[1], v[2], v[3]) - v[4];
        else if (o->t == 'C') q = hypotf(X - v[0], Y - v[1]) - v[2];
        else if (o->t == 'R') q = fabsf(hypotf(X - v[0], Y - v[1]) - v[2]) - v[3];
        else if (o->t == 'A') q = fmaxf(fabsf(hypotf(X, Y) - v[0]) - v[1], (fabsf(Y) - fabsf(X) * 0.9f) * 0.74f);
        else if (o->t == 'B') q = cv_rbox(X - v[0], Y - v[1], v[2], v[3], v[4]);
        d = fminf(d, q); }
    return d;
}
static void cv_car(const ov_canvas *cv, float cx, float cy, float r, int k, int white) {   // the picture over a soft shadow (nothing of it is further than 72 pixels from the centre)
    static const uint8_t dark[4] = {0, 0, 0, 255}; uint8_t c[4] = {255, 255, 255, 255}; if (!white) memcpy(c, C3_CAR[k].rgb, 3);
    car_prim o[8]; int n = cv_car_read(C3_CAR[k].shape, o, 8); float m = r * 72 / 92;
    for (int y = (int)(cy - m) - 1; y <= (int)(cy + m) + 1; y++) for (int x = (int)(cx - m) - 1; x <= (int)(cx + m) + 1; x++) {
        float d = cv_car_d(o, n, (x + 0.5f - cx) / r * 92, (y + 0.5f - cy) / r * 92), sh = 1 - fmaxf(d, 0) / 9.f;
        if (sh > 0) cv_blend(cv, x, y, dark, 0.55f * sh * sh);
        cv_blend(cv, x, y, c, 0.5f - d * r / 92); }
}
// (c3menu7) the smooth letters (ui_font.h, distance fields): any size, bolder with w (font pixels added to each side). A text with a character they do not have
// (Chinese, a save's name) is drawn in the pixel font as before
static const ui_glyph *ui_find(uint32_t code) {
    int a = 0, b = (int)(sizeof UI_GLYPHS / sizeof *UI_GLYPHS) - 1;
    while (a <= b) { int m = (a + b) / 2; if (UI_GLYPHS[m].code == code) return &UI_GLYPHS[m]; if (UI_GLYPHS[m].code < code) a = m + 1; else b = m - 1; }
    return NULL;
}
static int ui_has(const char *t) { if (!dm_is_c3()) return 0; while (*t) if (!ui_find(pf_next(&t))) return 0; return 1; }
static float ui_width(const char *t, float cap, float track) { float w = 0; int n = 0; while (*t) { const ui_glyph *g = ui_find(pf_next(&t)); if (g) { w += g->adv; n++; } } return w * cap / UI_CAP + (n > 1 ? (n - 1) * track : 0); }
static float ui_level(const ui_glyph *g, int x, int y) { if (x < 0 || y < 0 || x >= g->w || y >= g->h) return 0; int c = (unsigned char)UI_SDF[g->at + y * g->w + x]; return (float)(c - 48 - (c > 92)); }
static void ui_text(const ov_canvas *cv, float x, float cy, const char *t, float cap, float w, float track, const uint8_t c[4]) {   // x: the left edge, cy: the capitals' middle
    float k = cap / UI_CAP, base = cy + cap / 2;
    while (*t) {
        const ui_glyph *g = ui_find(pf_next(&t)); if (!g) continue;
        if (g->w) {
            float gx = x + g->l * k, gy = base + g->t * k;
            for (int py = (int)floorf(gy); py <= (int)(gy + g->h * k); py++) for (int px = (int)floorf(gx); px <= (int)(gx + g->w * k); px++) {
                float u = (px + 0.5f - gx) / k - 0.5f, v = (py + 0.5f - gy) / k - 0.5f; int iu = (int)floorf(u), iv = (int)floorf(v); float fu = u - iu, fv = v - iv;
                float l = (ui_level(g, iu, iv) * (1 - fu) + ui_level(g, iu + 1, iv) * fu) * (1 - fv) + (ui_level(g, iu, iv + 1) * (1 - fu) + ui_level(g, iu + 1, iv + 1) * fu) * fv;
                float d = (l / 31.5f - 1) * UI_REACH + w; if (l > 0.5f) cv_blend(cv, px, py, c, d * k + 0.5f);
            }
        }
        x += g->adv * k + track;
    }
}
#define UI_SCALE 7.0f   // the smooth capital for one step of the pixel font's whole sizes (PF_CAP rows: Roboto reads as large when a little smaller)
static float cv_text_w(const char *s, int scale) { return ui_has(s) ? ui_width(s, UI_SCALE * scale, 0) : (float)(pf_width(dm_overlay_font(), s) * scale); }
typedef struct { const ov_canvas *cv; const uint8_t *c; } cv_ink;
static void cv_text_plot(void *u, int x, int y) { const cv_ink *k = u; cv_blend(k->cv, x, y, k->c, 1); }
static void cv_text_px(const ov_canvas *cv, float x, float cy, const char *s, int scale, const uint8_t c[4]) {   // x: the left edge
    cv_ink k = {cv, c}; pf_draw(dm_overlay_font(), s, (int)(x + 0.5f), (int)(cy + PF_CAP * scale / 2.0f + 0.5f), scale, cv_text_plot, &k);
}
static void cv_text(const ov_canvas *cv, float x, float cy, const char *s, int scale, const uint8_t c[4]) {
    if (ui_has(s)) ui_text(cv, x, cy, s, UI_SCALE * scale, 0, 0, c); else cv_text_px(cv, x, cy, s, scale, c);
}
static const uint8_t C_WHITE[4] = {255, 255, 255, 255}, C_ACCENT[4] = {0, 196, 230, 255}, C_HOT[4] = {255, 64, 48, 255};
static void ov_menu_icon(const ov_canvas *cv, const ov_ctl *c, const float b[4]) {   // the menu button: a dark pill with a ring and three bars
    static const uint8_t fill[4] = {20, 20, 26, 170}, ring[4] = {255, 255, 255, 210};
    float r = b[3], t = fmaxf(2, r * 0.07f);
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++) {
        float d = ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]);
        cv_blend(cv, x, y, fill, 0.5f - d); cv_blend(cv, x, y, ring, fminf(0.5f - d, 0.5f + d + t));
    }
    float bw = r * 0.50f, bt = fmaxf(2, r * 0.11f), gap = r * 0.30f, cx = b[0], cy = b[1];
    for (int k = -1; k <= 1; k++) cv_rrect(cv, cx - bw, cy + k * gap - bt / 2, cx + bw, cy + k * gap + bt / 2, bt / 2, C_WHITE);
}
// the text entry (front_android.c front_text_input), in the pause menu's panel: the game's title for it, the field with the text and a caret, the keyboard
// (overlay_layout.h ov_kb_*: the same rectangles the touches are tested against) with the highlighted key, and the controller's keys
static void ov_text_panel(const ov_canvas *cv) {
    char title[128], text[256]; int sel, shift; if (!dm_text_entry(title, sizeof title, text, sizeof text, &sel, &shift)) return;
    float W = (float)cv->w, H = (float)cv->h, p[4] = {0, 0, W, H}, pad = W * 0.03f;
    static const uint8_t bg[4] = {14, 14, 20, 236}, field[4] = {255, 255, 255, 30}, key[4] = {255, 255, 255, 26}, dim[4] = {200, 200, 210, 255};
    cv_rrect(cv, 0, 0, W, H, H * 0.03f, bg);
    int ts = (int)fmaxf(1, roundf(H * 0.045f / PF_CAP)), xs = (int)fmaxf(1, roundf(H * 0.06f / PF_CAP)), ks = (int)fmaxf(1, roundf(H * 0.05f / PF_CAP)), hs = (int)fmaxf(1, roundf(H * 0.036f / PF_CAP));
    float room = W - 4 * pad;
    while (title[0] && cv_text_w(title, ts) > room) pf_chop(title, strlen(title));   // a long title is cut
    cv_text(cv, (W - cv_text_w(title, ts)) / 2, H * 0.07f, title, ts, C_WHITE);
    cv_rrect(cv, pad, H * 0.14f, W - pad, H * 0.27f, H * 0.02f, field);
    char shown[260]; snprintf(shown, sizeof shown, "%s_", text);   // the caret
    const char *s = shown; while (*s && cv_text_w(s, xs) > room) pf_next(&s);   // the end of a long text
    cv_text(cv, 2 * pad, H * 0.205f, s, xs, C_WHITE);
    const char *wide[4] = {TR("Shift", "大小写"), TR("Space", "空格"), TR("Del", "退格"), TR("OK", "确定")};
    for (int i = 0; i < OVK_N; i++) {
        float r[4]; ov_kb_key(i, p, r);
        int on = i == sel || (i == OVK_SHIFT && shift);
        cv_rrect(cv, r[0], r[1], r[0] + r[2], r[1] + r[3], r[3] * 0.18f, i == sel ? C_ACCENT : on ? field : key);
        char one[2] = {(char)ov_kb_char(i, shift), 0}; const char *l = i < 40 ? one : wide[i - 40];
        int ls = ks; while (ls > 1 && cv_text_w(l, ls) > r[2] * 0.85f) ls--;   // a wide key's word fits inside it
        cv_text(cv, r[0] + (r[2] - cv_text_w(l, ls)) / 2, r[1] + r[3] / 2, l, ls, i == OVK_OK && i != sel ? C_ACCENT : C_WHITE);
    }
    const char *k = TR("A key  B delete  Y shift  + OK  - cancel", "A 输入  B 删除  Y 大小写  + 确定  - 取消");   // one line, centred, smaller until it fits
    while (hs > 1 && cv_text_w(k, hs) > W - 2 * pad) hs--;
    cv_text(cv, (W - cv_text_w(k, hs)) / 2, H * 0.95f, k, hs, dim);
}
static const uint8_t C_BG[4] = {10, 18, 26, 228}, C_LINE[4] = {255, 255, 255, 40}, C_HI[4] = {255, 255, 255, 34}, C_DIM[4] = {200, 200, 210, 255}, C_OFF[4] = {80, 80, 92, 255},
                     C_KNOB_OFF[4] = {215, 215, 222, 255};
static void cv_button(const ov_canvas *cv, const float b[4], const char *l, int fill, int held) {   // a rounded button with its word, as large as fits
    static const uint8_t face[4] = {255, 255, 255, 30}, rim[4] = {255, 255, 255, 90};
    float rad = b[3] * 0.28f; cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], rad, held ? C_WHITE : rim);
    cv_rrect(cv, b[0] + 2, b[1] + 2, b[0] + b[2] - 2, b[1] + b[3] - 2, rad - 2, held ? C_ACCENT : fill ? C_ACCENT : face);
    int s = (int)fmaxf(1, roundf(b[3] * 0.40f / PF_CAP)); while (s > 1 && cv_text_w(l, s) > b[2] * 0.82f) s--;
    cv_text(cv, b[0] + (b[2] - cv_text_w(l, s)) / 2, b[1] + b[3] / 2, l, s, C_WHITE);
}
// The pause menu (overlay_layout.h: the rows, the tabs, the slider's track), in the raster's panel rectangle. Its letters are as large as a row allows (0.30 of
// its height, about 2.7 mm on a 6.7" phone and 3.6 mm on the 8.8" tablet) and smaller only when the widest row would not fit beside its control
int dm_c3_sens(int aim) __attribute__((weak)), dm_c3_hudrow(void) __attribute__((weak));   // front_android.c: the finger's look, 1..100; the HUD row
static int ovm_sens(int it) { return ov_c3_sens_no(it) >= 0; }
int dm_c3_run_pct(void) __attribute__((weak));   // front_android.c (c3corsa1)
static const char *ovm_label(int it) {
    switch (it) {
    case OVM_OVERLAY: return TR("Show gamepad", "显示手柄");
    case OVM_OPACITY: return TR("Opacity", "透明度");
    case OVM_C3_SENS: return TR("Look sensitivity", "灵敏度");
    case OVM_C3_SENSA: return TR("Aim sensitivity", "瞄准灵敏度");
    case OVM_C3_SENSG: return TR("Gyro sensitivity", "陀螺仪灵敏度");
    case OVM_C3_SENSGA: return TR("Gyro aim sensitivity", "陀螺仪瞄准灵敏度");
    case OVM_C3_RUN: return TR("Run distance", "奔跑距离");   // (c3corsa1)
    case OVM_EDIT: return TR("Edit layout", "编辑布局");
    case OVM_RUMBLE: return TR("Rumble", "震动");
    case OVM_FPS: return TR("Show FPS, watts, battery temp.", "显示帧率");
    case OVM_SR: return TR("Super resolution", "超级分辨率");
    case OVM_STRETCH: return TR("Fill screen", "铺满屏幕");
    case OVM_SHARP: return TR("Sharpness", "锐度");
    case OVM_MODE: return TR("Mode", "模式");
    case OVM_EXPORT: return TR("Export save", "导出存档");
    case OVM_IMPORT: return TR("Import save", "导入存档");
    case OVM_PAD: return TR("Face buttons", "按键布局");
    case OVM_FRAMEGEN: return TR("Frame generation", "帧生成");
    case OVM_FG_TARGET: return TR("Target FPS", "目标帧率");
    case OVM_FG_IMPORT: return "Lossless.dll";
    case OVM_AUDIO: return TR("Audio output", "音频输出");
    case OVM_ZONE: return TR("Stick area", "摇杆区域");
    case OVM_ROW_FPS: return TR("FPS row", "帧率行");
    case OVM_ROW_SOC: return TR("SOC row", "SoC 行");
    case OVM_ROW_BAT: return TR("BAT row", "电量行");
    case OVM_ROW_DRV: return TR("Driver row", "驱动行");
    case OVM_ROW_GRAPH: return TR("Graph row", "帧时图");
    case OVM_POS: return TR("Position", "位置");
    case OVM_COLOUR: return TR("Colour", "颜色");
    case OVM_OUTLINE: return TR("Outline", "描边");
    case OVM_SIZE: return TR("Size", "大小");
    case OVM_RESUME: return TR("Resume", "继续游戏");
    case OVM_EXIT: return TR("Exit game", "退出游戏");
    case OVM_PIN: return dm_profile_restart() ? TR("Profile (restart)", "帧率档位 (重启)") : TR("Profile", "帧率档位");
    case OVM_OC: return TR("GPU turbo", "GPU 超频");
    case OVM_MOTION: return TR("Motion aiming", "体感瞄准");
    case OVM_DYN: return TR("Dynamic resolution", "动态分辨率");
    case OVM_LANG: return TR("Language", "语言");
    case OVM_HAPT: return TR("Touch feedback", "触感反馈");
    case OVM_C3_AA: return TR("Automatic armour", "自动护甲");
    case OVM_C3_ZL: return TR("Aim: lock with a tap", "瞄准：点按锁定");
    case OVM_C3_BOW: return TR("Bow: aim off after the shot", "弓：射击后取消瞄准");
    case OVM_C3_SLOW: return TR("Slow motion in the weapon menu", "武器菜单慢动作");
    case OVM_C3_SWIPE: return TR("Action swipe", "动作滑动");
    case OVM_C3_RING: return TR("Outline on the pressed button", "按键轮廓");
    case OVM_C3_USE: return TR("Use button", "使用键");
    case OVM_C3_HAND: return TR("One hand for every action (beta)", "所有动作一只手 (beta)");
    case OVM_C3_HUDSZ: return TR("Minimap size", "小地图大小");   // (c3hudsz2) the size applies only with the minimap moved up
    case OVM_C3_HUDPOS: return TR("Minimap place", "小地图位置");
    case OVM_C3_ACT: return TR("Action cross", "动作十字");
    case OVM_C3_JCS: return TR("Jump / crouch", "跳跃/下蹲");   // (c3jcs1)
    case OVM_C3_DLOOK: return TR("Direct look (beta)", "直接视角 (beta)");   // (c3dlook1)
    case OVM_C3_KD: return TR("Silent kill difficulty (restart)", "暗杀（重启）");   // (c3kill3) the user: one row, easy or the game's own, with what each means
    case OVM_C3_HINTS: return TR("Written hints (restart)", "文字提示（重启）");   // (c3hints1)
    case OVM_C3_SHAPE: return TR("Screen shape (restart)", "画面比例（重启）");   // (c3forma1)
    case OVM_C3_ARR: return TR("Bow: quick arrow choice", "弓：快速选箭");   // (c3scelta1)
    case OVM_C3_SKP: return TR("Silent kill button", "暗杀按键");   // (c3silpop1)
    case OVM_C3_HUDO: return TR("Original ammo (restart)", "原版弹药（重启）");   // (c3hudo1)
    case OVM_C3_ICO: return TR("Icons (restart)", "图标（重启）");   // (c3styles1)
    case OVM_C3_HSTYLE: return TR("HUD", "HUD");
    case OVM_C3_TABST: return TR("Top tab", "顶部标签");
    case OVM_C3_AMMO: return TR("Ammo in the centre", "中央弹药");
    case OVM_C3_CTL: return TR("Physical controller", "实体手柄");
    case OVM_C3_CLOAKST: return TR("Cloak key", "隐身键");
    case OVM_T_ASYNC: return TR("Background pipelines", "后台管线");
    case OVM_T_ORDER: return TR("Keep the draw order", "保持绘制顺序");
    case OVM_T_NAN: return TR("Fix NaN pixels (restart)", "修复 NaN 像素 (重启)");
    case OVM_T_QVP: return TR("Per-queue NVN state (restart)", "按队列 NVN 状态 (重启)");   // nx2arm-c3: the host's dynamic resolution (DM_DYN_SCALE, live)
    default: return "";
    }
}
static const char *ovm_button(int it) {
    switch (it) {
    case OVM_EDIT: return TR("Edit", "编辑");
    case OVM_EXPORT: return TR("Export", "导出");
    case OVM_FG_IMPORT:
    case OVM_IMPORT: return TR("Import", "导入");
    case OVM_AUDIO: return TR("Select", "选择");
    default: return NULL;
    }
}
static const char *ovm_mode(int i) { return i ? TR("Docked", "底座") : TR("Handheld", "掌机"); }
static const char *ovm_pad(int i) { if (dm_is_c3() && !dm_ui_zh()) return i ? "Xbox" : "Switch";   // (c3pad4) A at the bottom, or on the right
    return i ? TR("Label", "标签") : TR("Position", "位置"); }   // a controller's face buttons (front_android.c pad_labels)
static const char *ovm_target(int i) { return i ? TR("No limit", "不限帧") : "60 FPS"; }
static const char *ovm_zone(int i) { return i ? TR("Half", "半屏") : TR("Circle", "圆圈"); }   // the sticks' touch area (dm_overlay_stick_zone); "Half screen" was the widest row, and the widest row sets every label's size (ov_menu_panel)
static const char *ovm_seg(int it, int i) { return it == OVM_C3_USE ? (i ? TR("Fixed", "固定") : TR("Pop-up", "弹出")) : it == OVM_LANG ? (i ? "Italiano" : "English") : it == OVM_MODE ? ovm_mode(i) : it == OVM_PAD ? ovm_pad(i) : it == OVM_FG_TARGET ? ovm_target(i) : ovm_zone(i); }   // a two-segment row's names
static int ov_fps_pin_cur(void) { const char *e = getenv("DM_FPS_PIN"); int v = e ? atoi(e) : 0; return v == 40 ? 1 : v == 60 ? 2 : 0; }   // nx2arm-c3: 30, 40, 60 (no Low: it broke the sky)   // the profile row: 0 = 30, 1 = 30 Low, 2 = 40, 3 = 60, 4 = 60 Low
static int ov_gpu_turbo_cur(void) { const char *e = getenv("DM_GPU_TURBO"); return e && strcmp(e, "0") != 0; }   // the GPU turbo row's live value (on for any setting but 0: auto and need turbo too)
static int ov_tst_cur(int it) { int k = it - OVM_T_ASYNC; const char *e = getenv(OVM_T_ENV[k]); return e ? atoi(e) != 0 : OVM_T_DEF[k]; }   // nx2arm-c3: a Tests row's value
static int ov_dyn_cur(void) { const char *e = getenv("DM_DYN_SCALE"); return e && e[0] && strcmp(e, "0") != 0; }   // nx2arm-c3: the host's dynamic resolution on (any level)
static int ov_motion_cur(void) { const char *e = getenv("DM_MOTION"); return !(e && !atoi(e)); }   // the Motion aiming row's live value (off only at DM_MOTION=0; unset is on, as the front's shake_start reads it)
static int ov_use_mode(void) { return !dm_c3_sw || !dm_c3_sw(C3SW_USEFIX) ? 0 : dm_c3_sw(C3SW_USEKEY) ? 3 : dm_c3_sw(C3SW_USERING) ? 2 : 1; }   // nx2arm-c3: pop-up, fixed hand, white circle, key
int dm_hapt_on(void) __attribute__((weak)), dm_c3_slow_level(void) __attribute__((weak));   // nx2arm-c3: front_android.c
int dm_c3_hudorig(void) __attribute__((weak)); int dm_c3_hudlive(void) __attribute__((weak)); int dm_c3_kill_saved(void) __attribute__((weak)); int dm_c3_icostyle_saved(void) __attribute__((weak));   // (c3hudo1)   // (c3styles1) front_android.c
int dm_c3_hints_saved(void) __attribute__((weak)), dm_c3_silpop(void) __attribute__((weak));   // (c3hints1, c3silpop1) front_android.c
int dm_c3_icostyle(void) __attribute__((weak));   // (c3styles3) the style this run started with
int dm_c3_hudsz_idx(void) __attribute__((weak)), dm_c3_hudpos_saved(void) __attribute__((weak));   // nx2arm-c3 (c3hud1): front_android.c
int dm_c3_menu_sym(uint32_t btn) __attribute__((weak));   // loader.c
int dm_c3_cross_off(void) __attribute__((weak)), dm_c3_act(void) __attribute__((weak)), dm_c3_hstyle(void) __attribute__((weak)), dm_c3_tabst(void) __attribute__((weak)), dm_c3_ammo_on(void) __attribute__((weak)), dm_c3_ctl_mode(void) __attribute__((weak)), dm_c3_cloakst(void) __attribute__((weak)), dm_c3_top(void) __attribute__((weak));   // nx2arm-c3 (c3menu1): front_android.c, the menu style rows (live)
int dm_c3_shape_saved(void) __attribute__((weak));   // (c3forma1) front_android.c
static int ov_val_n(int it) { return it == OVM_C3_SHAPE ? 4 : it == OVM_C3_KD ? 3 : it == OVM_C3_HSTYLE ? 4 : it == OVM_C3_CLOAKST ? 2 : it == OVM_C3_JCS ? 3 : it == OVM_C3_ICO || it == OVM_C3_HUDO || it == OVM_C3_HINTS || it == OVM_C3_SKP || it == OVM_C3_ACT || it == OVM_C3_TABST || it == OVM_C3_AMMO ? 2 : it == OVM_C3_HSTYLE || it == OVM_C3_CTL ? 3 : it == OVM_C3_HUDSZ ? 4 : it == OVM_C3_HUDPOS ? 2 : it == OVM_C3_SLOW ? 4 : it == OVM_C3_USE ? 2 : it == OVM_POS ? FPSO_POS_N : it == OVM_COLOUR ? FPSO_COLOUR_N : it == OVM_OUTLINE ? FPSO_OUTLINE_N : it == OVM_SIZE ? FPSO_SIZE_N : it == OVM_PIN ? 3 : 0; }   // the choice rows' values
int dm_ov_choices(int item) { return ov_val_n(item); }   // (c3menu7) front_android.c: back is all the others forward
static const char *ov_val_name(int it, int v) {
    if (it == OVM_C3_SHAPE) return v == 1 ? "20:9" : v == 2 ? "16:9" : v == 3 ? "16:10" : TR("Automatic", "自动");   // (c3forma1)
    if (it == OVM_C3_KD) return v == 2 ? TR("Very easy (3 m, 360)", "很简单 (3 m, 360)") : v ? TR("Easy (3 m, 240)", "简单 (3 m, 240)") : TR("Original (2 m, 140)", "原版 (2 m, 140)");   // (c3kill3)
    if (it == OVM_PIN) return v == 1 ? "40" : v == 2 ? "60" : "30";
    if (it == OVM_C3_HUDSZ) return v == 1 ? "80%" : v == 2 ? "90%" : v == 3 ? "100%" : "70%";
    if (it == OVM_C3_HUDPOS) return v == 1 ? TR("Original", "原始") : TR("High", "高");
    if (it == OVM_C3_CLOAKST) return v == 1 ? TR("Circle", "圆圈") : v == 2 ? TR("Classic", "经典") : TR("Eye", "眼睛");   // (c3menu2)
    if (it == OVM_C3_HINTS) return v ? TR("Yes", "是") : TR("No", "否");   // (c3hints1)
    if (it == OVM_C3_SKP) return v ? TR("Hand pop-up", "弹出手") : TR("Original (melee key)", "原始（近战键）");   // (c3silpop1)
    if (it == OVM_C3_HUDO) return v ? TR("Yes", "是") : TR("No", "否");   // (c3hudo1)
    if (it == OVM_C3_ICO) return v == 1 ? TR("Nanosuit", "纳米服") : TR("Colour", "彩色");   // (c3styles1)
    if (it == OVM_C3_JCS) return v == 1 ? TR("One key: arrows", "一个键：箭头") : v == 2 ? TR("One key: swipe", "一个键：滑动") : TR("Two keys", "两个键");   // (c3jcs1 / c3jcs2) arrows, off (two keys), one key, swiped up or down
    if (it == OVM_C3_ACT) return v ? TR("No", "否") : TR("Yes", "是");   // (c3beta1) the Actions row: the cross, off or on   // (c3menu1)
    if (it == OVM_C3_HSTYLE) return v == 1 ? TR("Bars", "条") : v == 2 ? TR("Arcs", "弧形") : v == 3 ? dm_c3_hudlive && dm_c3_hudlive() ? TR("Original", "原版") : TR("Original (restart)", "原版（重启）") : TR("Tab", "标签");   // (c3menu3)
    if (it == OVM_C3_TABST) return v ? TR("Gear", "齿轮") : TR("Tab", "标签");   // (c3tab2: the tab is empty now)
    if (it == OVM_C3_CTL) return v == 1 ? TR("Yes", "是") : v == 2 ? TR("No", "否") : TR("Automatic (beta)", "自动 (beta)");
    if (it == OVM_C3_AMMO) return v ? TR("No", "否") : TR("Yes", "是");
    if (it == OVM_C3_CTL) return v == 1 ? TR("Yes", "是") : v == 2 ? TR("No", "否") : TR("Automatic", "自动");
    if (it == OVM_C3_SLOW) return v == 0 ? TR("Original (off)", "原版（关）") : v == 1 ? "2x" : v == 2 ? "5x" : "10x";
    if (it == OVM_C3_USE) return v ? TR("Fixed", "固定") : TR("Pop-up", "弹出");   // (c3use2026-12-18) two only   // nx2arm-c3: the three new ones are still being refined
    return it == OVM_POS ? FPSO_POS_NAMES[v] : it == OVM_COLOUR ? FPSO_COLOUR_NAMES[v] : it == OVM_OUTLINE ? FPSO_OUTLINE_NAMES[v] : FPSO_SIZE_NAMES[v];
}
static int ov_val_cur(int it, int o) { return it == OVM_C3_SHAPE ? (dm_c3_shape_saved ? dm_c3_shape_saved() : 0) : it == OVM_C3_KD ? (dm_c3_kill_saved ? dm_c3_kill_saved() : 0) : it == OVM_C3_HINTS ? (dm_c3_hints_saved ? dm_c3_hints_saved() : 1) : it == OVM_C3_SKP ? (dm_c3_silpop ? dm_c3_silpop() : 0) : it == OVM_C3_HUDO ? (dm_c3_hudorig ? dm_c3_hudorig() : 0) : it == OVM_C3_ICO ? (dm_c3_icostyle_saved ? dm_c3_icostyle_saved() : 0) : it == OVM_C3_JCS ? (dm_c3_sw ? (dm_c3_sw(C3SW_JCOFF) ? 0 : dm_c3_sw(C3SW_JCTS) ? 2 : 1) : 0) : it == OVM_C3_CLOAKST ? (dm_c3_cloakst ? dm_c3_cloakst() : 0) : it == OVM_C3_ACT ? (dm_c3_cross_off ? dm_c3_cross_off() : 1) : it == OVM_C3_HSTYLE ? (dm_c3_hudrow ? dm_c3_hudrow() : 0) : it == OVM_C3_TABST ? (dm_c3_tabst ? dm_c3_tabst() : 0) : it == OVM_C3_AMMO ? (dm_c3_ammo_on ? !dm_c3_ammo_on() : 0) : it == OVM_C3_CTL ? (dm_c3_ctl_mode ? dm_c3_ctl_mode() : 0) : it == OVM_C3_HUDSZ ? (dm_c3_hudsz_idx ? dm_c3_hudsz_idx() : 0) : it == OVM_C3_HUDPOS ? (dm_c3_hudpos_saved ? dm_c3_hudpos_saved() : 0) : it == OVM_C3_SLOW ? (dm_c3_slow_level ? dm_c3_slow_level() : 4) : it == OVM_C3_USE ? ov_use_mode() : it == OVM_PIN ? ov_fps_pin_cur() : it == OVM_POS ? fpso_pos(o) : it == OVM_COLOUR ? fpso_colour(o) : it == OVM_OUTLINE ? fpso_outline(o) : fpso_size(o); }
static float ov_val_w(int it, int is) {   // the widest value's width
    float w = 0; for (int v = 0; v < ov_val_n(it); v++) w = fmaxf(w, cv_text_w(ov_val_name(it, v), is)); return w;
}
static int ovm_bit(int it) { return it == OVM_OVERLAY ? 0 : it == OVM_RUMBLE ? 1 : it == OVM_SR ? 23 : it == OVM_FRAMEGEN ? OVM_FRAMEGEN_BIT : 3; }   // the switch's bit in dm_menu_state (overlay_layout.h); the rows without a bit (Fill screen, the GPU turbo) read their live values instead
int dm_c3_arrow_menu(void) __attribute__((weak));   // front_android.c
static int ov_switch_on(int st, int it, int fo, int disabled) {   // a switch row, on or off
    return it >= OVM_ROW_FPS && it <= OVM_ROW_GRAPH ? fpso_rows(fo) >> (it - OVM_ROW_FPS) & 1 : it == OVM_HAPT ? (dm_hapt_on ? dm_hapt_on() : 1) : it == OVM_C3_ARR ? (dm_c3_arrow_menu ? dm_c3_arrow_menu() : 1) : it == OVM_OC ? ov_gpu_turbo_cur() : it == OVM_STRETCH ? dm_overlay_stretch() : it == OVM_MOTION ? ov_motion_cur() : it == OVM_DYN ? ov_dyn_cur() : it >= OVM_T_ASYNC && it <= OVM_T_QVP ? ov_tst_cur(it) : it >= OVM_C3_AA && it <= OVM_C3_RING ? (dm_c3_sw ? dm_c3_sw(it - OVM_C3_AA) : 0) : it == OVM_C3_HAND ? (dm_c3_sw ? dm_c3_sw(C3SW_HAND) : 0) : it == OVM_C3_DLOOK ? (dm_c3_sw ? dm_c3_sw(C3SW_DLOOK) : 0) : !disabled && (st >> ovm_bit(it) & 1);
}
// (c3menu7) Crysis 3's own menu: smooth letters, a panel with two corners cut as the game's HUD and the Nanosuit keys, the notes in the rows' names ("beta", "restart") as small
// tags. The rows, the tabs, the sliders and the halves of the bottom row are where overlay_layout.h puts them, as before: the touches are the same
static void ov_accent(uint8_t a[4]) { static const uint8_t c[2][4] = {{53, 212, 245, 255}, {110, 235, 190, 255}}; memcpy(a, c[dm_c3_icostyle && dm_c3_icostyle() == 1], 4); }   // the icon style's colour
static void cv_cut(const ov_canvas *cv, float x0, float y0, float x1, float y1, float cut, float t, const uint8_t *fill, const uint8_t *edge) {   // a box, its top right and bottom left corners cut; t: the edge's width
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2, m = (hx + hy - cut) * 0.70710678f;
    for (int y = (int)floorf(y0); y <= (int)y1; y++) for (int x = (int)floorf(x0); x <= (int)x1; x++) {
        float px = x + 0.5f - cx, py = y + 0.5f - cy, d = fmaxf(fmaxf(fabsf(px) - hx, fabsf(py) - hy), fabsf(px - py) * 0.70710678f - m);
        if (fill) cv_blend(cv, x, y, fill, 0.5f - d);
        if (edge && d > -t - 1) cv_blend(cv, x, y, edge, fminf(0.5f - d, 0.5f + d + t));
    }
}
static int ov_c3_label(const char *l, char *name, int cap, const char *tag[2]) {   // "Icons (beta, restart)": the name, and its notes as tags; another bracket stays in the name
    const char *b = strrchr(l, '('); int n = 0; snprintf(name, (size_t)cap, "%s", l); if (!b || b == l) return 0;
    static const struct { const char *in, *out; } T[] = {{"beta", "BETA"}, {"restart", "RESTART"}, {"riavvio", "RIAVVIO"}, {"al riavvio", "RIAVVIO"}, {"experimental", "TEST"}, {"sperimentale", "TEST"}, {"prova", "TEST"}};
    char in[48]; snprintf(in, sizeof in, "%s", b + 1); char *e = strchr(in, ')'); if (!e) return 0; *e = 0;
    for (char *sv = NULL, *w = strtok_r(in, ",", &sv); w; w = strtok_r(NULL, ",", &sv)) {
        while (*w == ' ') w++; const char *o = NULL; for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(w, T[i].in)) o = T[i].out;
        if (!o || n == 2) return 0; tag[n++] = o;
    }
    int len = (int)(b - l); while (len > 0 && l[len - 1] == ' ') len--; if (len < cap) name[len] = 0; return n;
}
static void ov_c3_menu_panel(const ov_canvas *cv, int st, int position) {
    static const uint8_t BG[4] = {9, 18, 21, 238}, LN[4] = {255, 255, 255, 30}, TX[4] = {234, 246, 242, 255}, DIM[4] = {143, 168, 164, 255}, OFF[4] = {255, 255, 255, 40}, KNOB[4] = {185, 199, 196, 255}, INK[4] = {7, 17, 15, 255},
        BR[4] = {223, 233, 230, 90}, RED[4] = {226, 84, 78, 255}, NOFILL[4] = {255, 255, 255, 10};
    uint8_t AC[4], SOFT[4], HL[4]; ov_accent(AC); memcpy(SOFT, AC, 4); SOFT[3] = 100; memcpy(HL, AC, 4); HL[3] = 40;
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], cap = rh * 0.255f, small = rh * 0.15f; int fo = dm_fps_opts();
    int tab = (st >> 8 & 1) | (st >> 19 & 1) << 1 | (st >> OVM_TAB_BIT2 & 1) << 2, sel = dm_menu_sel ? dm_menu_sel() : (st >> 4 & 15) - 1, op = OV_OPACITY_MIN + 5 * (st >> 9 & 15);
    float offset = fmaxf(0, fminf(ov_menu_scroll_rows(position), ov_menu_scroll_limit(tab)));
    const int solo = dm_c3_solo ? dm_c3_solo() : 0;
    if (!solo) {   // the panel: its ground and a thin edge, then the corners' runs of it thicker
        float W = p[2], H = p[3], cut = rh * 0.55f, t = fmaxf(1, rh * 0.018f), T = fmaxf(2, rh * 0.05f), L = rh * 2.2f, V = rh * 1.3f;
        cv_cut(cv, 0, 0, W, H, cut, t, BG, SOFT);
        cv_rrect(cv, 0, 0, L, T, 0, AC); cv_rrect(cv, 0, 0, T, V, 0, AC); cv_rrect(cv, W - L, H - T, W, H, 0, AC); cv_rrect(cv, W - T, H - V, W, H, 0, AC);
        cv_rrect(cv, W - L, 0, W - cut, T, 0, AC); cv_rrect(cv, W - T, cut, W, V, 0, AC); cv_rrect(cv, 0, H - V, T, H - cut, 0, AC); cv_rrect(cv, cut, H - T, L, H, 0, AC);
        for (int k = 0; k < 2; k++) {   // the cuts
            float ax = k ? 0 : W - cut, ay = k ? H - cut : 0, bx = ax + cut, by = ay + cut, off = T * 0.5f * (k ? 1 : -1) * 0.70710678f;
            for (int y = (int)ay; y <= (int)by; y++) for (int x = (int)ax - 1; x <= (int)bx; x++) { float d = cv_seg(x + 0.5f, y + 0.5f, ax + off, ay - off, bx + off, by - off) - T * 0.5f;
                float px = x + 0.5f - W / 2, py = y + 0.5f - H / 2; if (fabsf(px - py) * 0.70710678f <= (W / 2 + H / 2 - cut) * 0.70710678f + 0.5f) cv_blend(cv, x, y, AC, 0.5f - d); }
        }
    }
    float first[4], last[4]; ov_menu_rowrect(p, 1, first); ov_menu_rowrect(p, OVM_VIEW_ROWS - 1, last);
    uint32_t top = (uint32_t)ceilf(first[1]), bottom = (uint32_t)floorf(last[1]);
    ov_canvas body = *cv; body.y0 += top; body.h = bottom > top ? bottom - top : 0;
    for (int row = 0; row < OVM_ROWS; row++) {
        if (!ov_menu_scroll_rowrect(p, tab, offset, row, r)) continue;
        int it = ov_menu_item(tab, row), in_body = row > 0 && row < OVM_ROWS - 1; if (it < 0 || (solo && it != solo - 1)) continue;
        const ov_canvas *c = in_body ? &body : cv; float shift = in_body ? top : 0, slot = ov_menu_scroll_slot(tab, offset, row), pp[4] = {p[0], p[1] - shift, p[2], p[3]};
        r[1] -= shift; float cy = r[1] + rh / 2, x0 = r[0] + rh * 0.24f, x1 = r[0] + rw - rh * 0.24f;
        if (it == OVM_TAB) {   // the names, the open one white over a run of the accent
            int n = ovm_tabs(); float tw = rw / n, tc = cap * 0.94f, tr = tc * 0.13f;
            for (int k = 0; k < n; k++) while (tc > 6 && ui_width(OVM_TAB_NAMES[k], tc, tr) > tw * 0.9f) tc -= 0.5f;
            cv_rrect(c, r[0], r[1] + rh * 0.90f - 1, r[0] + rw, r[1] + rh * 0.90f, 0, LN);
            for (int k = 0; k < n; k++) {
                float w = ui_width(OVM_TAB_NAMES[k], tc, tr), cx = r[0] + (k + 0.5f) * tw;
                if (k == tab) cv_rrect(c, cx - w / 2 - tc * 0.4f, r[1] + rh * 0.90f - fmaxf(2, rh * 0.05f), cx + w / 2 + tc * 0.4f, r[1] + rh * 0.90f, 0, AC);
                ui_text(c, cx - w / 2, r[1] + rh * 0.48f, OVM_TAB_NAMES[k], tc, k == tab ? 0.35f : 0.1f, tr, k == tab ? C_WHITE : DIM);
            }
            continue;
        }
        if (it == OVM_RESUME) {   // Exit game on the left half, Resume on the right (menu_touch splits at the same midline)
            int armed = dm_menu_exit_armed(); const char *w[2] = {armed ? TR("Exit game?", "退出游戏?") : ovm_label(OVM_EXIT), ovm_label(OVM_RESUME)};
            float bh = rh * 0.72f, m = rh * 0.12f, y0 = cy - bh / 2 + rh * 0.04f, cut = bh * 0.26f;
            for (int k = 0; k < 2; k++) {
                float a = r[0] + (k ? rw / 2 + m : 0), b = r[0] + (k ? rw : rw / 2 - m), tw = ui_width(w[k], cap, cap * 0.05f);
                cv_cut(c, a, y0, b, y0 + bh, cut, fmaxf(1, rh * 0.02f), k ? AC : armed ? RED : NOFILL, k ? NULL : armed ? RED : BR);
                ui_text(c, (a + b - tw) / 2, y0 + bh / 2, w[k], cap, 0.3f, cap * 0.05f, k ? INK : TX);
            }
            continue;
        }
        if (solo) cv_cut(c, r[0], r[1] + rh * 0.07f, r[0] + rw, r[1] + rh * 0.93f, rh * 0.18f, 1, BG, NULL);   // (its own ground)
        else if (in_body && ov_menu_group(it)) {   // the space above the group (ov_menu_gap) has its name, and a thin line to the end of the row
            const char *g = dm_ui_it() ? tr_it(ov_menu_group(it)) : ov_menu_group(it); float gc = rh * 0.165f, gt = gc * 0.12f, gy = r[1] - rh * 0.22f, gw = ui_width(g, gc, gt);
            ui_text(c, r[0] + rh * 0.24f, gy, g, gc, 0.35f, gt, AC); cv_rrect(c, r[0] + rh * 0.24f + gw + gc * 1.2f, gy - 0.5f, r[0] + rw - rh * 0.24f, gy + 0.5f + rh * 0.008f, 0, LN);
        }
        { static const uint8_t CARD[4] = {255, 255, 255, 16}, EDGE[4] = {255, 255, 255, 34}; int on = row == sel && !dm_menu_row_off(it);   // the whole row is the key
            cv_cut(c, r[0], r[1] + rh * 0.07f, r[0] + rw, r[1] + rh * 0.93f, rh * 0.18f, fmaxf(1, rh * (on ? 0.026f : 0.014f)), on ? HL : CARD, on ? AC : EDGE); }
        int val = ov_val_n(it), slider = it == OVM_OPACITY || it == OVM_SHARP || it == OVM_C3_RUN || ovm_sens(it); const char *btn = ovm_button(it); int segs = it == OVM_MODE || it == OVM_PAD || it == OVM_ZONE || it == OVM_FG_TARGET || it == OVM_LANG;
        float room = slider ? rw * 0.40f - rh * 0.5f : val || segs || btn ? rw * (1 - OV_C3_VAL_W) - rh * 0.4f : rw - rh * 1.8f;   // the name's
        char name[96]; const char *tag[2]; int tags = ov_c3_label(ovm_label(it), name, sizeof name, tag); if (val && !tags) { char v0[64]; tags = ov_c3_label(ov_val_name(it, ov_val_cur(it, fo)), v0, sizeof v0, tag); }   // (a value that waits for a restart, the HUD's Original: the row says so)
        float nc = cap, need;
        for (;; nc -= 0.5f) { need = ui_width(name, nc, 0); for (int k = 0; k < tags; k++) need += ui_width(tag[k], small, small * 0.1f) + small * 1.9f; if (need <= room || nc <= 6) break; }
        ui_text(c, x0, cy, name, nc, 0, 0, TX);
        float tx = x0 + ui_width(name, nc, 0) + small * 0.9f;
        for (int k = 0; k < tags; k++) {
            float w = ui_width(tag[k], small, small * 0.1f), a = tx, b = tx + w + small * 1.1f, hh = small * 0.98f;
            cv_cut(c, a, cy - hh, b, cy + hh, small * 0.5f, fmaxf(1, rh * 0.014f), NULL, SOFT); ui_text(c, a + small * 0.55f, cy, tag[k], small, 0.35f, small * 0.1f, AC); tx = b + small * 0.6f;
        }
        if (slider) {
            int v = it == OVM_OPACITY ? op : (st >> 13 & 7) * 25; float span = it == OVM_OPACITY ? (float)(OV_OPACITY_MAX - OV_OPACITY_MIN) : 100.0f, lvl = it == OVM_OPACITY ? (float)(op - OV_OPACITY_MIN) : (float)v;
            if (it == OVM_C3_RUN) { v = dm_c3_run_pct ? dm_c3_run_pct() : 200; span = OV_C3_RUN_MAX - OV_C3_RUN_MIN; lvl = (float)(v - OV_C3_RUN_MIN); }
            if (ovm_sens(it)) { v = dm_c3_sens ? dm_c3_sens(ov_c3_sens_no(it)) : 50; span = OV_C3_SENS_MAX - OV_C3_SENS_MIN; lvl = (float)(v - OV_C3_SENS_MIN); }   // (c3corsa1)
            float t[3]; ov_menu_track(pp, slot, t); float f = lvl / span, th = fmaxf(2, rh * 0.055f); f = f < 0 ? 0 : f > 1 ? 1 : f;
            cv_rrect(c, t[0], t[1] - th / 2, t[0] + t[2], t[1] + th / 2, th / 2, OFF); cv_rrect(c, t[0], t[1] - th / 2, t[0] + f * t[2], t[1] + th / 2, th / 2, AC); cv_disc(c, t[0] + f * t[2], t[1], rh * 0.15f, C_WHITE);
            char s[8]; if (it == OVM_C3_RUN) snprintf(s, sizeof s, v % 100 ? "%d.%d" : "%d", v / 100, v % 100 / 10); else snprintf(s, sizeof s, ovm_sens(it) ? "%d" : "%d%%", v); ui_text(c, x1 - ui_width(s, cap, 0), cy, s, cap, 0.2f, 0, C_WHITE);
        } else if (it == OVM_EXPORT && (st >> 20 & 7) != OVX_IDLE) {   // the export's outcome in place of its button
            char nm[64]; int x = dm_save_note(nm, sizeof nm), sc = (int)fmaxf(1, roundf(cap / UI_SCALE));
            const char *v = x == OVX_BUSY ? TR("Exporting...", "导出中...") : x == OVX_DONE ? nm : x == OVX_NOSAVE ? TR("No save yet", "还没有存档") : TR("Failed", "失败");
            while (sc > 1 && cv_text_w(v, sc) > x1 - tx - rh * 0.2f) sc--;
            cv_text(c, x1 - cv_text_w(v, sc), cy, v, sc, x == OVX_FAILED ? RED : AC);
        } else if (val || segs) {   // the value between two arrows (menu_touch: around the left one goes back, the rest of the row on)
            int cur = val ? ov_val_cur(it, fo) : it == OVM_LANG ? dm_ui_it() != 0 : it == OVM_MODE ? st >> 2 & 1 : it == OVM_PAD ? st >> 28 & 1 : it == OVM_ZONE ? dm_overlay_stick_zone() != 0 : st >> OVM_FG_UNCAPPED_BIT & 1;
            const char *nm = val ? ov_val_name(it, cur) : ovm_seg(it, cur); char vn[64]; const char *vt[2]; ov_c3_label(nm, vn, sizeof vn, vt);
            float a = r[0] + rw * (1 - OV_C3_VAL_W), b = x1, vc = cap, q = cap * 0.34f, t = fmaxf(1, rh * 0.026f); while (vc > 6 && ui_width(vn, vc, 0) > b - a - cap * 2.6f) vc -= 0.5f;
            uint8_t rgb[4] = {FPSO_RGB[fpso_colour(fo)][0], FPSO_RGB[fpso_colour(fo)][1], FPSO_RGB[fpso_colour(fo)][2], 255};
            ui_text(c, (a + b - ui_width(vn, vc, 0)) / 2, cy, vn, vc, 0.25f, 0, it == OVM_COLOUR ? rgb : C_WHITE);
            for (int k = 0; k < 2; k++) { float ex = k ? b - t : a + t, bx = k ? ex - q : ex + q;   // the arrows
                for (int y = (int)(cy - q) - 3; y <= (int)(cy + q) + 3; y++) for (int x = (int)fminf(ex, bx) - 3; x <= (int)fmaxf(ex, bx) + 3; x++) cv_blend(c, x, y, AC, 0.5f - (cv_seg(x + 0.5f, fabsf(y + 0.5f - cy), ex, 0, bx, q) - t)); }
        } else if (btn) {
            float w = fmaxf(ui_width(btn, cap * 0.92f, 0) + cap * 2.4f, rw * 0.14f), hh = rh * 0.31f;
            cv_cut(c, x1 - w, cy - hh, x1, cy + hh, hh * 0.5f, fmaxf(1, rh * 0.022f), row == sel ? HL : NOFILL, AC); ui_text(c, x1 - (w + ui_width(btn, cap * 0.92f, 0)) / 2, cy, btn, cap * 0.92f, 0.2f, 0, C_WHITE);
        } else {   // a switch
            int disabled = it == OVM_FRAMEGEN && !(st >> OVM_FG_AVAILABLE_BIT & 1), on = ov_switch_on(st, it, fo, disabled); float h = rh * 0.40f, w = h * 2.0f, k = h * 0.5f;
            cv_rrect(c, x1 - w, cy - k, x1, cy + k, k, on ? AC : OFF); cv_disc(c, on ? x1 - k : x1 - w + k, cy, k * 0.72f, on ? INK : disabled ? OFF : KNOB);
        }
        if (dm_menu_row_off(it)) { static const uint8_t VEIL[4] = {9, 18, 21, 176}; cv_rrect(c, r[0] - 1, r[1] + rh * 0.05f, r[0] + rw + 1, r[1] + rh * 0.95f, 0, VEIL); }   // grey: it does not count now
    }
    int count = ov_menu_body_count(tab), limit = ov_menu_scroll_limit(tab);
    if (limit && !solo) {   // more rows than the panel shows: how far down
        float a[4]; ov_menu_rowrect(p, 1, a); float h = body.h - rh * 0.2f, thumb = h * OVM_VISIBLE / count, x = p[2] - (p[2] - a[0] - a[2]) * 0.45f, w = fmaxf(2, rh * 0.04f), ty = rh * 0.1f + (h - thumb) * fminf(offset, limit) / limit;
        cv_rrect(&body, x - w / 2, rh * 0.1f, x + w / 2, rh * 0.1f + h, w / 2, LN); cv_rrect(&body, x - w / 2, ty, x + w / 2, ty + thumb, w / 2, AC);
    }
}
static void ov_menu_panel(const ov_canvas *cv, int st, int position) {
    if (dm_is_c3() && !dm_ui_zh()) { ov_c3_menu_panel(cv, st, position); return; }
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], gap = rh * 0.35f, sh = rh * 0.40f, sw = sh * 1.85f;
    int tab = (st >> 8 & 1) | (st >> 19 & 1) << 1 | (st >> OVM_TAB_BIT2 & 1) << 2, sel = dm_menu_sel ? dm_menu_sel() : (st >> 4 & 15) - 1, op = OV_OPACITY_MIN + 5 * (st >> 9 & 15), fo = dm_fps_opts();   // (bits 9..12: the opacity step, 13..15: the sharpness step)
    float offset = fmaxf(0, fminf(ov_menu_scroll_rows(position), ov_menu_scroll_limit(tab)));
    int is = (int)fmaxf(1, roundf(rh * 0.42f / PF_CAP));   // nx2arm-c3: larger letters (0.30 of a row before)
    for (; is > 1; is--) {   // the widest row: its label, a gap and its control
        float need = 0;
        for (int i = 0; i < OVM_RESUME; i++) {
            float lw = cv_text_w(ovm_label(i), is); const char *btn = ovm_button(i);
            float cw = ov_val_n(i) ? ov_val_w(i, is) + 2 * sh
                     : i == OVM_MODE || i == OVM_PAD || i == OVM_ZONE || i == OVM_LANG ? 2 * (fmaxf(cv_text_w(ovm_seg(i, 0), is), cv_text_w(ovm_seg(i, 1), is)) + sh)
                     : btn ? cv_text_w(btn, is) + 2 * sh
                     : sw + gap + fmaxf(cv_text_w(TR("ON", "开"), is), cv_text_w(TR("OFF", "关"), is));
            if (i == OVM_FG_TARGET) cw = 2 * ov_menu_fg_choice_width(r);
            need = fmaxf(need, i == OVM_OPACITY ? fmaxf(lw / 0.38f, cv_text_w("80%", is) / 0.14f)
                              : i == OVM_SHARP || i == OVM_C3_RUN || ovm_sens(i) ? fmaxf(lw / 0.38f, cv_text_w("100%", is) / 0.14f)
                              : lw + gap + cw + rh * 0.3f);
        }
        if (need <= rw) break;
    }
    cv_rrect(cv, 0, 0, p[2], p[3], rh * 0.18f, C_BG);
    {   // nx2arm-c3: a thin cyan frame with bracket corners (the mock-up)
        static const uint8_t FR[4] = {0, 196, 230, 150}, BR[4] = {0, 220, 255, 255};
        float t = fmaxf(2, rh * 0.03f), T = fmaxf(4, rh * 0.07f), L = rh * 0.55f, W = p[2], H = p[3];
        cv_rrect(cv, 0, 0, W, t, 0, FR); cv_rrect(cv, 0, H - t, W, H, 0, FR); cv_rrect(cv, 0, 0, t, H, 0, FR); cv_rrect(cv, W - t, 0, W, H, 0, FR);
        cv_rrect(cv, 0, 0, L, T, 0, BR); cv_rrect(cv, 0, 0, T, L, 0, BR); cv_rrect(cv, W - L, 0, W, T, 0, BR); cv_rrect(cv, W - T, 0, W, L, 0, BR);
        cv_rrect(cv, 0, H - T, L, H, 0, BR); cv_rrect(cv, 0, H - L, T, H, 0, BR); cv_rrect(cv, W - L, H - T, W, H, 0, BR); cv_rrect(cv, W - T, H - L, W, H, 0, BR);
    }
    float first[4], last[4]; ov_menu_rowrect(p, 1, first); ov_menu_rowrect(p, OVM_VIEW_ROWS - 1, last);
    uint32_t top = (uint32_t)ceilf(first[1]), bottom = (uint32_t)floorf(last[1]);
    ov_canvas body = *cv; body.y0 += top; body.h = bottom > top ? bottom - top : 0;
    for (int row = 0; row < OVM_ROWS; row++) {
        if (!ov_menu_scroll_rowrect(p, tab, offset, row, r)) continue;
        int it = ov_menu_item(tab, row), in_body = row > 0 && row < OVM_ROWS - 1;
        const ov_canvas *target = in_body ? &body : cv;
        float shift = in_body ? top : 0, slot = ov_menu_scroll_slot(tab, offset, row), paint_p[4] = {p[0], p[1] - shift, p[2], p[3]};
        r[1] -= shift; float cy = r[1] + rh / 2, x1 = r[0] + rw - rh * 0.15f;
        if (it < 0) continue;
        if (row == sel) cv_rrect(target, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (it == OVM_TAB) {   // the tabs: a segmented bar, the open one filled
            int OVM_TABS_N = ovm_tabs(); float th = rh * 0.70f, tw = rw / OVM_TABS_N, tg = rh * 0.12f;   // nx2arm-c3: one box per tab, the open one cyan
            static const uint8_t TB[4] = {40, 52, 62, 255}, TBO[4] = {0, 110, 135, 255};
            for (int k = 0; k < OVM_TABS_N; k++) {
                float a0 = r[0] + k * tw + (k ? tg / 2 : 0), a1 = r[0] + (k + 1) * tw - (k < OVM_TABS_N - 1 ? tg / 2 : 0);
                cv_rrect(target, a0, cy - th / 2, a1, cy + th / 2, th * 0.18f, k == tab ? C_ACCENT : C_LINE);
                cv_rrect(target, a0 + 2, cy - th / 2 + 2, a1 - 2, cy + th / 2 - 2, th * 0.16f, k == tab ? TBO : TB);
            }
            int ts = is;
            for (int k = 0; k < OVM_TABS_N; k++)
                while (ts > 1 && cv_text_w(OVM_TAB_NAMES[k], ts) > tw - sh) ts--;
            for (int k = 0; k < OVM_TABS_N; k++) cv_text(target, r[0] + k * tw + (tw - cv_text_w(OVM_TAB_NAMES[k], ts)) / 2, cy, OVM_TAB_NAMES[k], ts, k == tab ? C_WHITE : C_DIM);
            cv_rrect(target, r[0], r[1] + rh - 1, r[0] + rw, r[1] + rh, 0.5f, C_LINE);
            continue;
        }
        if (it == OVM_RESUME) {   // the bottom row: Exit game on the left half, Resume on the right, each centred in its half (menu_touch splits at the same midline)
            cv_rrect(target, r[0], r[1], r[0] + rw, r[1] + 1, 0.5f, C_LINE);
            const char *x = dm_menu_exit_armed() ? TR("Exit game?", "退出游戏?") : ovm_label(OVM_EXIT), *w = ovm_label(OVM_RESUME);
            {   // nx2arm-c3: two buttons, Esci (red) and Riprendi (cyan)
                static const uint8_t XR[4] = {230, 70, 70, 255}, XB[4] = {90, 24, 28, 255}, RB[4] = {0, 95, 120, 255};
                float bh = rh * 0.70f, m = rh * 0.25f;
                cv_rrect(target, r[0] + m, cy - bh / 2, r[0] + rw / 2 - m, cy + bh / 2, bh * 0.18f, XR); cv_rrect(target, r[0] + m + 2, cy - bh / 2 + 2, r[0] + rw / 2 - m - 2, cy + bh / 2 - 2, bh * 0.16f, XB);
                cv_rrect(target, r[0] + rw / 2 + m, cy - bh / 2, r[0] + rw - m, cy + bh / 2, bh * 0.18f, C_ACCENT); cv_rrect(target, r[0] + rw / 2 + m + 2, cy - bh / 2 + 2, r[0] + rw - m - 2, cy + bh / 2 - 2, bh * 0.16f, RB);
            }
            cv_text(target, r[0] + rw / 4 - cv_text_w(x, is) / 2, cy, x, is, C_WHITE);
            cv_text(target, r[0] + rw * 3 / 4 - cv_text_w(w, is) / 2, cy, w, is, C_WHITE);
            continue;
        }
        const char *lbl = ovm_label(it), *btn = ovm_button(it);
        cv_text(target, r[0] + rh * 0.15f, cy, lbl, is, C_WHITE);   // nx2arm-c3: labels white, as in the mock-up
        if (it == OVM_OPACITY || it == OVM_SHARP || it == OVM_C3_RUN || ovm_sens(it)) {   // a slider: its track, filled to the value, the knob and the percent
            int val = it == OVM_OPACITY ? op : (st >> 13 & 7) * 25;
            float span = it == OVM_OPACITY ? (float)(OV_OPACITY_MAX - OV_OPACITY_MIN) : 100.0f, lvl = it == OVM_OPACITY ? (float)(op - OV_OPACITY_MIN) : (float)val;
            if (it == OVM_C3_RUN) { val = dm_c3_run_pct ? dm_c3_run_pct() : 200; span = OV_C3_RUN_MAX - OV_C3_RUN_MIN; lvl = (float)(val - OV_C3_RUN_MIN); }
            if (ovm_sens(it)) { val = dm_c3_sens ? dm_c3_sens(ov_c3_sens_no(it)) : 50; span = OV_C3_SENS_MAX - OV_C3_SENS_MIN; lvl = (float)(val - OV_C3_SENS_MIN); }
            float t[3]; ov_menu_track(paint_p, slot, t); float f = lvl / span, th = fmaxf(2, rh * 0.08f), kr = rh * 0.20f;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            cv_rrect(target, t[0], t[1] - th / 2, t[0] + t[2], t[1] + th / 2, th / 2, C_OFF);
            cv_rrect(target, t[0], t[1] - th / 2, t[0] + f * t[2], t[1] + th / 2, th / 2, C_ACCENT);
            cv_disc(target, t[0] + f * t[2], t[1], kr, C_WHITE);
            char v[8]; if (it == OVM_C3_RUN) snprintf(v, sizeof v, val % 100 ? "%d.%d" : "%d", val / 100, val % 100 / 10); else snprintf(v, sizeof v, ovm_sens(it) ? "%d" : "%d%%", val); cv_text(target, x1 - cv_text_w(v, is), cy, v, is, C_WHITE);
        } else if (it == OVM_EXPORT && (st >> 20 & 7) != OVX_IDLE) {   // the export's outcome in place of its button: its name, or why there is none
            char nm[64], v[80]; int x = dm_save_note(nm, sizeof nm), vs = is;
            snprintf(v, sizeof v, "%s", x == OVX_BUSY ? TR("Exporting...", "导出中...") : x == OVX_DONE ? nm : x == OVX_NOSAVE ? TR("No save yet", "还没有存档") : TR("Failed", "失败"));
            while (vs > 1 && cv_text_w(v, vs) > rw - cv_text_w(lbl, is) - gap - rh * 0.3f) vs--;
            cv_text(target, x1 - cv_text_w(v, vs), cy, v, vs, x == OVX_FAILED ? C_ACCENT : C_WHITE);
        } else if (ov_val_n(it)) {   // the counter's corner, colour, outline and size: the value in a pill
            int cur = ov_val_cur(it, fo); const char *nm = ov_val_name(it, cur); float pw = ov_val_w(it, is) + 2 * sh, hh = rh * 0.46f;
            cv_rrect(target, x1 - pw, cy - hh / 2, x1, cy + hh / 2, hh / 2, C_OFF);
            const uint8_t *tc = C_WHITE, rgb[4] = {FPSO_RGB[fpso_colour(fo)][0], FPSO_RGB[fpso_colour(fo)][1], FPSO_RGB[fpso_colour(fo)][2], 255};
            cv_text(target, x1 - pw + (pw - cv_text_w(nm, is)) / 2, cy, nm, is, it == OVM_COLOUR ? rgb : tc);
        } else if (btn) {   // a button
            float bw = cv_text_w(btn, is) + 2 * sh, b[4] = {x1 - bw, cy - rh * 0.30f, bw, rh * 0.60f}; cv_button(target, b, btn, 0, 0);
        } else if (it == OVM_MODE || it == OVM_PAD || it == OVM_ZONE || it == OVM_FG_TARGET || it == OVM_LANG) {   // two segments, the current one filled: handheld (performance) | docked (resolution); by position | by label
            const char *seg[2] = {ovm_seg(it, 0), ovm_seg(it, 1)};
            int cur = it == OVM_C3_USE ? (dm_c3_sw ? dm_c3_sw(C3SW_USEFIX) : 0) : it == OVM_LANG ? dm_ui_it() != 0 : it == OVM_MODE ? st >> 2 & 1 : it == OVM_PAD ? st >> 28 & 1 : it == OVM_ZONE ? dm_overlay_stick_zone() != 0 : st >> OVM_FG_UNCAPPED_BIT & 1;
            float hh = rh * 0.46f, segw = it == OVM_FG_TARGET ? ov_menu_fg_choice_width(r) : fmaxf(cv_text_w(seg[0], is), cv_text_w(seg[1], is)) + sh, x0 = x1 - 2 * segw;
            cv_rrect(target, x0, cy - hh / 2, x1, cy + hh / 2, hh / 2, C_OFF);
            cv_rrect(target, x0 + cur * segw, cy - hh / 2, x0 + (cur + 1) * segw, cy + hh / 2, hh / 2, C_ACCENT);
            int ts = is;
            while (ts > 1 && fmaxf(cv_text_w(seg[0], ts), cv_text_w(seg[1], ts)) > segw - sh) ts--;
            for (int k = 0; k < 2; k++) cv_text(target, x0 + k * segw + (segw - cv_text_w(seg[k], ts)) / 2, cy, seg[k], ts, k == cur ? C_WHITE : C_DIM);
        } else {   // a switch
            int disabled = it == OVM_FRAMEGEN && !(st >> OVM_FG_AVAILABLE_BIT & 1);
            int on = ov_switch_on(st, it, fo, disabled); float sx0 = x1 - sw;
            cv_rrect(target, sx0, cy - sh / 2, x1, cy + sh / 2, sh / 2, on ? C_ACCENT : C_OFF);
            cv_disc(target, on ? x1 - sh / 2 : sx0 + sh / 2, cy, sh / 2 - fmaxf(2, sh * 0.1f), on ? C_WHITE : disabled ? C_DIM : C_KNOB_OFF);
            const char *word = disabled ? TR("Unavailable", "不可用") : on ? TR("ON", "开") : TR("OFF", "关");
            int ws = is;
            while (ws > 1 && cv_text_w(word, ws) > sx0 - 2 * gap - r[0] - cv_text_w(lbl, is)) ws--;
            cv_text(target, sx0 - gap - cv_text_w(word, ws), cy, word, ws, on ? C_WHITE : C_DIM);
        }
    }
    int count = ov_menu_body_count(tab), limit = ov_menu_scroll_limit(tab);
    if (limit) {
        float a[4]; ov_menu_rowrect(p, 1, a);
        float height = body.h, thumb = height * OVM_VISIBLE / count, x = p[2] - (p[2] - a[0] - a[2]) * 0.5f, width = fmaxf(2, rh * 0.035f);
        float thumb_top = (height - thumb) * fminf(offset, limit) / limit;
        cv_rrect(&body, x - width / 2, 0, x + width / 2, height, width / 2, C_OFF);
        cv_rrect(&body, x - width / 2, thumb_top, x + width / 2, thumb_top + thumb, width / 2, C_DIM);
    }
}
// The layout editor's toolbar and prompt (overlay_layout.h ov_ed_*), at half the window's scale in the raster's panel rectangle: the toolbar at its top, the
// prompt under it (gfx_vk_present.c ov_render draws each where overlay_layout.h puts it)
int dm_is_c3(void);
static void ov_ed_rects_for(float W, float H, float pw, float ph, float tb[4], float pr[4]) {
    float a[4], b[4]; ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, b);
    float k = fminf(1, pw / a[2]); k = fminf(k, (ph - b[3] / 2 - 4) / a[3]); if (k < 0.5f) k = 0.5f;   // (c3edpad1) as sharp as the raster's room allows (it was half the window's scale)
    tb[0] = 0; tb[1] = 0; tb[2] = fminf(a[2] * k, pw); tb[3] = a[3] * k;
    pr[0] = 0; pr[1] = tb[3] + 2; pr[2] = fminf(b[2] / 2, pw); pr[3] = fminf(b[3] / 2, ph - pr[1]);
}
static void ov_ed_rects(float tb[4], float pr[4]) { ov_ed_rects_for((float)g_sext.width, (float)g_sext.height, (float)g_ov.pw, (float)g_ov.ph, tb, pr); }
static const char *ov_ctl_name(const ov_ctl *c) {
    if (dm_is_c3() && dm_c3_car_pad() && ov_c3_car(c) >= 0) { int k = ov_c3_car(c); return TR(C3_CAR[k].en, C3_CAR[k].zh); }   // (c3auto)
    if (dm_is_c3() && dm_c3_ctx_mask() == ~0u && c->kind == OV_BUTTON) switch (c->btn) {   // (c3edpad1) on the game's pad: what the key does, not its Switch letter
    case DM_BTN_ZR: return TR("Fire", "开火"); case DM_BTN_ZL: return TR("Aim", "瞄准"); case DM_BTN_B: return TR("Jump", "跳跃"); case DM_BTN_A: return TR("Crouch", "下蹲");
    case DM_BTN_Y: return TR("Use / reload", "使用/换弹"); case DM_BTN_X: return TR("Change weapon", "切换武器"); case DM_BTN_L: return TR("Armour", "护甲"); case DM_BTN_R: return TR("Cloak", "隐身");
    case DM_BTN_LS: return TR("Run", "奔跑"); case DM_BTN_RS: return TR("Melee", "近战"); case DM_BTN_UP: return TR("Binoculars", "望远镜"); case DM_BTN_DOWN: return TR("Bow", "弓");
    case DM_BTN_LEFT: return TR("Fire mode", "射击模式"); case DM_BTN_RIGHT: return TR("Explosives", "爆炸物"); case DM_C3_BTN_GRENADE: return TR("Grenade", "手雷");
    case DM_C3_BTN_NIGHTVIS: return TR("Night vision", "夜视"); case DM_C3_BTN_WEAPONMENU: return TR("Weapon menu", "武器菜单"); case DM_C3_BTN_USE: return TR("Use hand", "使用手势");
    case DM_C3_BTN_WHEEL: return TR("Cross", "十字"); case DM_BTN_MINUS: return TR("Suit menu", "战甲菜单"); case DM_BTN_PLUS: return TR("Pause", "暂停"); default: break; }
    if (dm_is_c3() && dm_c3_ctx_mask() != ~0u && c->kind == OV_BUTTON && dm_c3_menu_sym) switch (dm_c3_menu_sym((uint32_t)c->btn)) {   // (c3editor1) the menus' symbols by name
    case 1: return TR("Select", "确认"); case 2: return TR("Back", "返回"); case 3: return TR("Zoom", "缩放"); case 4: return TR("Previous", "上一页"); case 5: return TR("Next", "下一页"); case 6: return TR("Skip", "跳过"); case 7: return TR("Package I", "套装 I"); case 8: return TR("Package II", "套装 II"); case 9: return TR("Package III", "套装 III"); default: break; }
    if (dm_is_c3() && dm_c3_ctx_mask() != ~0u && c->kind == OV_BUTTON && (c->btn == DM_C3_BTN_WEAPONMENU || c->btn == DM_BTN_MINUS)) return TR("Back", "返回");   // (c3edpad2) drawn as the back arrow there
    return c->kind == OV_STICK_L ? TR("Left stick", "左摇杆") : c->kind == OV_STICK_R ? TR("Right stick", "右摇杆")
         : c->kind == OV_DPAD ? TR("D-pad", "十字键") : c->kind == OV_MENU ? TR("Menu button", "菜单键")
         : !strcmp(c->label, "-") ? TR("Minus", "减号键") : !strcmp(c->label, "+") ? TR("Plus", "加号键") : c->label;
}
static const char *ov_ed_word(int i) {
    switch (i) {
    case OVE_SMALLER: return "-";
    case OVE_BIGGER: return "+";
    case OVE_RESET: return TR("Reset", "重置");
    case OVE_CANCEL: return TR("Exit", "退出");   // (c3edpad1: "Annulla" is Undo in Italian)
    case OVE_PREV: return "<";
    case OVE_NEXT: return ">";
    case OVE_UNDO: return TR("Undo", "撤销");
    case OVE_SAVE: return TR("Save", "保存");
    case OVE_GRID: return TR("Grid: Off", "网格：关");
    case OVE_HIDE: return TR("Hide", "隐藏");
    case OVE_WHEEL: return "Metti in ruota";   // (patch-c3wsel1)
    case OVE_CROSS: return dm_c3_cross_off && dm_c3_cross_off() ? TR("Cross: Off", "十字：关") : TR("Cross: On", "十字：开");   // (c3edcross1)
    case OVE_DISCARD: return TR("Discard", "放弃");
    case OVE_KEEP: return TR("Keep editing", "继续编辑");
    default: return "";
    }
}
// (c3edpad1) the editor's words at any size, smooth: the pixel font's dots as small rectangles that cover part of a pixel (cv_text takes whole sizes only, so the words
// of one row came out in two sizes). A little heavier than the plain font
typedef struct { float *a, f; int w, h; } ed_ink;
static void ed_plot(void *u, int x, int y) {
    const ed_ink *k = u; float g = k->f * 0.16f, x0 = x * k->f + 2 - g, x1 = (x + 1) * k->f + 2 + g, y0 = y * k->f + 2 - g, y1 = (y + 1) * k->f + 2 + g;
    for (int py = (int)y0; py <= (int)y1 && py < k->h; py++) for (int q = (int)x0; q <= (int)x1 && q < k->w; q++) { if (py < 0 || q < 0) continue;
        float cx = fminf(x1, q + 1) - fmaxf(x0, q), cy = fminf(y1, py + 1) - fmaxf(y0, py), *c = &k->a[py * k->w + q]; if (cx > 0 && cy > 0) *c = fminf(1, *c + cx * cy); }
}
static float ed_text_w(const char *t, float cap) { if (ui_has(t)) return ui_width(t, cap * 0.86f, 0); return pf_width(dm_overlay_font(), t) * cap / PF_CAP; }
static void ed_text(const ov_canvas *cv, float cx, float cy, const char *t, float cap, const uint8_t c[4]) {   // centred on (cx, cy); cap: the capitals' height
    if (ui_has(t)) { ui_text(cv, cx - ed_text_w(t, cap) / 2, cy, t, cap * 0.86f, 0, 0, c); return; }   // (c3menu7)
    float f = cap / PF_CAP; int w = (int)(pf_width(dm_overlay_font(), t) * f) + 6, h = (int)((PF_CAP + 8) * f) + 6; float *a = calloc((size_t)w * h, sizeof *a); if (!a) return;
    ed_ink k = {a, f, w, h}; pf_draw(dm_overlay_font(), t, 0, PF_CAP + 4, 1, ed_plot, &k);
    int x0 = (int)roundf(cx - (w - 4) / 2.0f), y0 = (int)roundf(cy - (4 + PF_CAP / 2.0f) * f - 2);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (a[y * w + x] > 0.02f) cv_blend(cv, x0 + x, y0 + y, c, a[y * w + x]);
    free(a);
}
static const uint8_t ED_BG[4] = {16, 22, 25, 236}, ED_FACE[4] = {44, 55, 60, 255}, ED_RIM[4] = {96, 112, 118, 255}, ED_ON[4] = {12, 92, 108, 255}, ED_FADE[4] = {92, 104, 110, 255}, ED_RED[4] = {120, 42, 42, 255};
enum { ED_PLAIN, ED_LIT, ED_MAIN, ED_GONE, ED_BAD };
static void ed_button(const ov_canvas *cv, const float b[4], const char *l, float cap, int look, int held) {   // a flat key as the gamepad's: a dark face, a thin rim; lit: cyan rim; gone: nothing to do
    float rad = b[3] * 0.24f, t = fmaxf(1.5f, b[3] * 0.035f); const uint8_t *rim = held || look == ED_LIT || look == ED_MAIN ? C_ACCENT : ED_RIM, *face = held ? C_ACCENT : look == ED_MAIN || look == ED_LIT ? ED_ON : look == ED_BAD ? ED_RED : ED_FACE;
    if (look != ED_GONE) { cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], rad, rim); cv_rrect(cv, b[0] + t, b[1] + t, b[0] + b[2] - t, b[1] + b[3] - t, rad - t, face); }
    else cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], rad, C_HI);
    if (l) ed_text(cv, b[0] + b[2] / 2, b[1] + b[3] / 2, l, cap, look == ED_GONE ? ED_FADE : C_WHITE);
}
static void ed_stroke(const ov_canvas *cv, float x0, float y0, float x1, float y1, float r, const uint8_t c[4]) { int n = (int)(hypotf(x1 - x0, y1 - y0) / fmaxf(1, r * 0.6f)) + 1; for (int i = 0; i <= n; i++) cv_disc(cv, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, r, c); }
static void ov_edit_panel(const ov_canvas *cv, int st, float W, float H) {
    float tb[4], pr[4]; ov_ed_rects_for(W, H, (float)cv->w, (float)cv->h, tb, pr);
    int held = (st >> 4 & 15) - 1, sel = (st >> 8 & 255) - 1; if (sel >= OV_N) sel = -1;
    int hid = (st & OVE_SEL_HIDDEN) != 0, pad = OVE_PAD(st), can_hide = sel >= 0 && (hid ? OV_CTLS[sel].kind != OV_MENU : !ov_ed_keep(&OV_CTLS[sel], dm_is_c3() ? pad : 0)), c3 = dm_is_c3(), cross = !(dm_c3_cross_off && dm_c3_cross_off()), grid = (st & OVE_GRID_ON) != 0;
    // (c3edpad1) the user: the editor was poor to look at, and the pads could not be gone through. The first row: the pad's name between two arrows, a dot for each pad;
    // the second: the chosen control with its size between - and +, Hide, Undo; the third: Grid, Cross, Reset, Exit, Save. All its words in one size
    cv_rrect(cv, tb[0], tb[1], tb[0] + tb[2], tb[1] + tb[3], tb[3] * 0.10f, ED_BG);
    const char *pn = pad == 1 ? TR("Menu pad", "菜单手柄") : pad == 2 ? TR("Weapon menu pad", "武器菜单手柄") : pad == 3 ? TR("Suit menu pad", "战甲菜单手柄") : pad == 4 ? TR("Vehicle pad", "载具手柄") : TR("Game pad", "游戏手柄");
    float pc = tb[3] * 0.085f; while (pc > 6 && ed_text_w(pn, pc) > tb[2] * 0.70f) pc -= 0.5f;
    ed_text(cv, tb[0] + tb[2] / 2, tb[1] + tb[3] * 0.135f, pn, pc, C_WHITE);
    if (c3) for (int k = 0; k < 5; k++) cv_disc(cv, tb[0] + tb[2] / 2 + (k - 2.f) * tb[3] * 0.085f, tb[1] + tb[3] * 0.265f, tb[3] * (k == pad ? 0.022f : 0.015f), k == pad ? C_ACCENT : ED_FADE);
    const char *w[OVE_N]; for (int i = 0; i < OVE_N; i++) w[i] = ov_ed_word(i);
    w[OVE_GRID] = grid ? TR("Grid: On", "网格：开") : TR("Grid: Off", "网格：关"); if (hid) w[OVE_HIDE] = TR("Show", "显示");
    float cap = tb[3] * 0.075f;
    for (int i = 0; i < OVE_N; i++) { float b[4]; if (i == OVE_WHEEL || i <= OVE_BIGGER || i == OVE_PREV || i == OVE_NEXT) continue; ov_ed_button(i, tb, b); while (cap > 6 && ed_text_w(w[i], cap) > b[2] * 0.88f) cap -= 0.5f; }
    for (int i = 0; i < OVE_N; i++) { float b[4]; ov_ed_button(i, tb, b);
        if (i == OVE_WHEEL || ((i == OVE_PREV || i == OVE_NEXT) && !c3)) continue;   // (c3edwheel2) not shown
        int look = i == OVE_SAVE ? ED_MAIN : (i == OVE_GRID && grid) || (i == OVE_HIDE && hid) || (i == OVE_CROSS && cross) ? ED_LIT : ED_PLAIN;
        if ((i == OVE_UNDO && !(st & OVE_UNDO_OK)) || (i == OVE_CROSS && pad) || (i == OVE_HIDE && !can_hide)) look = ED_GONE;
        int sign = i <= OVE_BIGGER || i == OVE_PREV || i == OVE_NEXT; ed_button(cv, b, sign ? NULL : w[i], cap, look, i == held);
        float cx = b[0] + b[2] / 2, cy = b[1] + b[3] / 2, a = b[3] * 0.20f, q = fmaxf(1, b[3] * 0.045f);
        if (i <= OVE_BIGGER) { ed_stroke(cv, cx - a, cy, cx + a, cy, q, C_WHITE); if (i == OVE_BIGGER) ed_stroke(cv, cx, cy - a, cx, cy + a, q, C_WHITE); }
        else if (sign) { float d = i == OVE_PREV ? -1 : 1; ed_stroke(cv, cx - d * a * 0.5f, cy - a, cx + d * a * 0.5f, cy, q, C_WHITE); ed_stroke(cv, cx + d * a * 0.5f, cy, cx - d * a * 0.5f, cy + a, q, C_WHITE); } }
    { char pct[16]; float b0[4], b1[4]; ov_ed_button(OVE_SMALLER, tb, b0); ov_ed_button(OVE_BIGGER, tb, b1); float x = (b0[0] + b0[2] + b1[0]) / 2, room = (b1[0] - b0[0] - b0[2]) * 0.92f, y = b0[1], h = b0[3];
      const char *nm = sel >= 0 ? ov_ctl_name(&OV_CTLS[sel]) : TR("All keys", "全部按键"); float nc = cap * 1.12f; while (nc > 6 && ed_text_w(nm, nc) > room) nc -= 0.5f;
      { int dm_c3_ed_pct(void) __attribute__((weak)); snprintf(pct, sizeof pct, "%d%%", dm_is_c3() && dm_c3_ed_pct ? dm_c3_ed_pct() : OVE_PCT(st)); }
      ed_text(cv, x, y + h * (sel >= 0 ? 0.27f : 0.5f), nm, nc, sel >= 0 ? C_WHITE : C_DIM); if (sel >= 0) ed_text(cv, x, y + h * 0.76f, pct, cap, C_ACCENT); }
    if (!(st & 1)) return;
    cv_rrect(cv, pr[0], pr[1], pr[0] + pr[2], pr[1] + pr[3], pr[3] * 0.10f, ED_BG);
    const char *q = TR("Discard your changes?", "放弃更改？"); float qc = pr[3] * 0.11f; while (qc > 6 && ed_text_w(q, qc) > pr[2] * 0.9f) qc -= 0.5f;
    ed_text(cv, pr[0] + pr[2] / 2, pr[1] + pr[3] * 0.27f, q, qc, C_WHITE);
    float kc = pr[3] * 0.09f; for (int i = OVE_DISCARD; i <= OVE_KEEP; i++) { float b[4]; ov_ed_button(i, pr, b); while (kc > 6 && ed_text_w(ov_ed_word(i), kc) > b[2] * 0.88f) kc -= 0.5f; }
    for (int i = OVE_DISCARD; i <= OVE_KEEP; i++) { float b[4]; ov_ed_button(i, pr, b); ed_button(cv, b, ov_ed_word(i), kc, i == OVE_DISCARD ? ED_BAD : ED_MAIN, i == held); }
}
// The save picker (overlay_layout.h OVS_*): the menu panel's rows, as front_android.c fills them (dm_save_rows); letters as the menu's (notes a little smaller),
// each kind of row at one size: the largest at which all its rows' two texts fit
static void ov_save_panel(const ov_canvas *cv, int st) {
    ov_srow rows[OVM_VIEW_ROWS]; if (!dm_save_rows(rows)) return;
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], gap = rh * 0.35f, room = rw - rh * 0.3f; int sel = (st >> 4 & 15) - 1, is0 = (int)fmaxf(1, roundf(rh * 0.30f / PF_CAP)), size[OVS_BACK + 1];
    for (int k = 0; k <= OVS_BACK; k++) size[k] = k == OVS_NOTE ? (int)fmaxf(1, roundf(is0 * 0.8f)) : is0;
    for (int row = 0; row < OVM_VIEW_ROWS; row++) { const ov_srow *q = &rows[row]; int *s = &size[q->style];
        while (*s > 1 && cv_text_w(q->left, *s) + (q->right[0] ? gap + cv_text_w(q->right, *s) : 0) > room) --*s; }
    cv_rrect(cv, 0, 0, p[2], p[3], rh * 0.18f, C_BG);
    for (int row = 0; row < OVM_VIEW_ROWS; row++) {
        const ov_srow *q = &rows[row]; ov_menu_rowrect(p, row, r); float cy = r[1] + rh / 2, x0 = r[0] + rh * 0.15f, x1 = r[0] + rw - rh * 0.15f;
        if (q->style == OVS_EMPTY) continue;
        int is = size[q->style];
        if (row == sel) cv_rrect(cv, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (q->style == OVS_BACK) { cv_rrect(cv, r[0], r[1], r[0] + rw, r[1] + 1, 0.5f, C_LINE); cv_text(cv, r[0] + (rw - cv_text_w(q->left, is)) / 2, cy, q->left, is, C_ACCENT); continue; }
        if (q->style == OVS_BUTTON) { float bw = fminf(rw, cv_text_w(q->left, is) + 4 * gap), b[4] = {r[0] + (rw - bw) / 2, cy - rh * 0.34f, bw, rh * 0.68f}; cv_button(cv, b, q->left, 1, row == sel); continue; }
        cv_text(cv, x0, cy, q->left, is, q->style == OVS_TITLE || row == sel ? C_WHITE : C_DIM);
        if (q->right[0]) cv_text(cv, x1 - cv_text_w(q->right, is), cy, q->right, is, C_DIM);
        if (q->style == OVS_TITLE) cv_rrect(cv, r[0], r[1] + rh - 1, r[0] + rw, r[1] + rh, 0.5f, C_LINE);
    }
}
static void ov_panel(int st, int position) {   // the pause menu, the text entry or the layout editor, for menu state st (dm_menu_state), into the panel's rows of the upload buffer
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh, g_ov.pw, g_ov.ph};
    for (uint32_t y = 0; y < g_ov.ph; y++) memset(g_ov.px + 4 * ((size_t)(cv.y0 + y) * g_ov.w), 0, (size_t)g_ov.pw * 4);
    if (st & OVT_ST) ov_text_panel(&cv);   // a text entry is open (dm_menu_state)
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)g_sext.width, (float)g_sext.height);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, position);
}
// The phone window uses the same menu raster as Vulkan, independently of the external swapchain.
#ifndef DM_LINUX   // the app's ExternalActivity reads the menu raster through these (JNI); there is no app on Linux
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuState(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_menu_state(); }
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuScroll(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_menu_scroll_position(); }
JNIEXPORT jintArray JNICALL Java_org_nx2a_ExternalActivity_externalMenuPixels(JNIEnv *env, jclass cls, jint W, jint H, jint st) {
    (void)cls;
    if (W <= 0 || H <= 0 || W > 8192 || H > 8192 || st < 0) return NULL;
    float r[4]; ov_menu_rect((float)W, (float)H, r);
    uint32_t w = (uint32_t)(r[2] / 2) + 1, h = (uint32_t)(r[3] / 2) + 1, maxw = (uint32_t)W / 2;
    if (w > maxw) w = maxw;
    if (!w || !h || (size_t)w * h > 16 * 1024 * 1024) return NULL;
    uint8_t *pixels = calloc((size_t)w * h, 4); if (!pixels) return NULL;
    ov_canvas cv = {pixels, w, 0, 0, w, h};
    if (st & 0x10000) ov_text_panel(&cv);
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)W, (float)H);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, dm_menu_scroll_position());
    size_t count = (size_t)w * h; jint *argb = malloc((count + 2) * sizeof *argb);
    if (!argb) { free(pixels); return NULL; }
    argb[0] = (jint)w; argb[1] = (jint)h;
    for (size_t i = 0; i < count; i++) { uint8_t *p = pixels + i * 4; argb[i + 2] = (jint)((uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]); }
    jintArray out = (*env)->NewIntArray(env, (jsize)(count + 2));
    if (out) (*env)->SetIntArrayRegion(env, out, 0, (jsize)(count + 2), argb);
    free(argb); free(pixels); return out;
}
#endif
static void ov_raster(uint8_t *px, uint32_t w, uint32_t h, uint32_t sh) {
    memset(px, 0, (size_t)w * (h + sh) * 4);
    int ts = h > 600 ? 3 : 2;
    for (int i = 0; i < OV_N && g_tt[g_ov.lay].ready != 1; i++) {   // (with a theme the controls are its sprites: the static layer stays empty)
        const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, (float)w, (float)h, b);
        if (c->kind == OV_MENU || ov_off(c)) continue;   // a sprite only; hidden by the player (the editor's open and close rasterize again)
        if (c->kind == OV_DPAD) {
            for (int k = 0; k < 4; k++) { float ox, oy, dr; ov_dpad_dir(k, &ox, &oy, &dr); ov_circle(px, w, h, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2], 2.5f); }
            continue;
        }
        if (ov_round(c)) ov_circle(px, w, h, b[0], b[1], b[2], c->kind == OV_BUTTON ? 2.5f : 3.0f);
        else ov_box_ring(px, w, h, c, b, 2.5f);
        int ls = ts; while (ls > 1 && PF_CAP * ls > fminf(b[2], b[3])) ls--;   // smaller on a small button (-, +)
        if (c->label[0]) ov_text(px, w, h, b[0], b[1], c->label, ls);
    }
    ov_canvas strip = {px, w, 0, 0, w, h + sh};
    for (int i = 0; i < SP_N; i++) {   // the sprites (the knobs are drawn only as sprites, where the finger has them)
        float x = g_ov.sp[i][0], y = g_ov.sp[i][1], r = g_ov.sp[i][2], b[4] = {x, y, r, g_ov.sp[i][3]}; if (!r) continue;
        if (i == SP_DISC) cv_disc(&strip, x, y, r, C_WHITE);
        else if (i >= SP_PART1 && i <= SP_PART6) { static const uint8_t k[2][4] = {{0, 0, 0, 90}, {236, 246, 242, 255}}; float cp = h * C3P_CAP, tr = cp * 0.06f, x0 = x - ui_width(C3P_NAME[i - SP_PART1], cp, tr) / 2;   // (c3parti1)
            for (int q = 0; q < 8; q++) ui_text(&strip, x0 + 1.6f * cosf(q * 0.7854f), y + 1.6f * sinf(q * 0.7854f), C3P_NAME[i - SP_PART1], cp, 0.35f, tr, k[0]);
            ui_text(&strip, x0, y, C3P_NAME[i - SP_PART1], cp, 0.35f, tr, k[1]); }
        else if (i == SP_PILL || i == SP_PILLR) {   // (c3pill1) the menu key: a dark ground, a thin edge in the look's colour, three lines; the second: its edge alone, red, over it when the game asks for + or -
            // (c3pill2) the user: like the other keys: a dark ground shaded from top to bottom, a thin edge. (c3pill3) round ends again, as it first was: no cut corners
            static const uint8_t ed[3][4] = {{225, 236, 233, 150}, {135, 210, 185, 190}, {240, 32, 36, 255}}, li[4] = {226, 240, 235, 255};
            float hh = g_ov.sp[i][3], A = r - 1.f, B = hh - 1.f, t = fmaxf(1.f, hh * (i == SP_PILL ? 0.055f : 0.16f)); int nano = dm_c3_icostyle && dm_c3_icostyle() == 1;
            for (int py = (int)(y - hh) - 1; py <= (int)(y + hh) + 1; py++) for (int px_ = (int)(x - r) - 1; px_ <= (int)(x + r) + 1; px_++) {
                float u = (float)px_ + 0.5f - x, v = (float)py + 0.5f - y, d = hypotf(fmaxf(fabsf(u) - (A - B), 0.f), v) - B, q = fmaxf(0.f, fminf(1.f, (v + hh) / (2 * hh)));
                uint8_t gr[4] = {(uint8_t)(52 - 36 * q), (uint8_t)(70 - 43 * q), (uint8_t)(72 - 43 * q), 184};
                if (i == SP_PILL) cv_blend(&strip, px_, py, gr, 0.5f - d);
                cv_blend(&strip, px_, py, ed[i == SP_PILLR ? 2 : nano], 0.5f - (fabsf(d + t * 0.5f) - t * 0.5f)); }
            if (i == SP_PILL) for (int q = -1; q <= 1; q++) cv_rrect(&strip, x - hh * 0.88f, y + (float)q * hh * 0.42f - hh * 0.075f, x + hh * 0.88f, y + (float)q * hh * 0.42f + hh * 0.075f, hh * 0.075f, li);
        }
        else if (i == SP_GDISC) { static const uint8_t g[4] = {60, 230, 90, 255}; cv_disc(&strip, x, y, r, g); }
        else if (i == SP_RING) cv_ring(&strip, x, y, r, fmaxf(2, r * 0.11f), C_WHITE);
        else if (i == SP_CAP) { static const uint8_t ca[4] = {38, 48, 50, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, ca); }   // (c3fondo1) the theme keys' ground
        else if (i == SP_EYE) cv_eye(&strip, x, y, r, C_WHITE, 1);
        else if (i == SP_EYEW) cv_eye(&strip, x, y, r, C_WHITE, 0);
        else if (i == SP_EYEC) { static const uint8_t ec[4] = {110, 215, 255, 255}; cv_eye(&strip, x, y, r, ec, 0); }   // (c3occhio7) the user: the Colour look's cloak in a colour too, light blue (white before)
        else if (i >= SP_FRING && i <= SP_CHEVR) cv_shape(&strip, x, y, r, i - SP_FRING, C_WHITE, C_WHITE);
        else if (i == SP_XPC || i == SP_XPG) { static const uint8_t am[4] = {14, 16, 18, 255}, re[4] = {232, 24, 28, 255}, mi[4] = {135, 210, 185, 255}; cv_shape(&strip, x, y, r, CVS_XP, i == SP_XPC ? am : mi, i == SP_XPC ? re : mi); }
        else if (i == SP_KEYR || i == SP_KEYF) { static const uint8_t hc[2][4] = {{110, 235, 190, 255}, {10, 24, 24, 255}}, dk[4] = {4, 12, 12, 255}; cv_shape(&strip, x, y, r, i == SP_KEYR ? CVS_KEYR : CVS_KEYF, hc[i - SP_KEYR], dk); }   // (c3nano1) the Nanosuit look's key: its edge, its ground
        else if (i == SP_XPW) cv_shape(&strip, x, y, r, CVS_XP, C_WHITE, C_WHITE);
        else if (i >= SP_CAR0 && i < SP_CAR0 + C3_CAR_N) cv_car(&strip, x, y, r, i - SP_CAR0, dm_c3_icostyle && dm_c3_icostyle() == 1);   // (c3auto)
        else if (i == SP_RY || i == SP_RV || i == SP_RG) { static const uint8_t c3[3][4] = {{255, 190, 40, 255}, {190, 110, 255, 255}, {60, 220, 120, 255}}; cv_ring(&strip, x, y, r, fmaxf(2, r * 0.09f), c3[i - SP_RY]); }   // nx2arm-c3
        else if (i == SP_KEY) { static const uint8_t d[4] = {28, 34, 42, 105}, e[4] = {230, 235, 240, 200}; cv_disc(&strip, x, y, r, d); cv_ring(&strip, x, y, r, fmaxf(2, r * 0.07f), e); }   // nx2arm-c3: a plain key (a lighter fill, as the theme keys)
        else if (i >= SP_HXA && i <= SP_HXY) { static const uint8_t k[4][4] = {{168, 104, 86, 255}, {116, 122, 166, 255}, {52, 132, 156, 255}, {58, 150, 112, 255}}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, k[i - SP_HXA]); }   // (c3esa1) the Nanosuit tones of A, B, X, Y
        else if (i == SP_RDISC) { static const uint8_t rd[4] = {235, 40, 40, 255}; cv_disc(&strip, x, y, r, rd); }
        else if (i == SP_GLOW || i == SP_GLOWR || i == SP_KEYG) {   // nx2arm-c3: a cyan outline with a soft fade outward (a rounded square, edge at 0.78 of the half width): the pressed key's outline
            static const uint8_t cy[4] = {0, 225, 255, 255}; float h = r * 0.74f, rad = r * 0.26f, t = fmaxf(1.0f, r * 0.03f), fade = r * 0.24f;   // (thin edge, a long soft fade outward)
            for (int py = (int)(y - r) - 2; py <= (int)(y + r) + 2; py++) for (int pxx = (int)(x - r) - 2; pxx <= (int)(x + r) + 2; pxx++) {
                float qx = fabsf(pxx + 0.5f - x) - (h - rad), qy = fabsf(py + 0.5f - y) - (h - rad);
                float d = sqrtf(fmaxf(qx, 0) * fmaxf(qx, 0) + fmaxf(qy, 0) * fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - rad;   // distance from the rounded square's edge
                if (i == SP_GLOWR) d = sqrtf((pxx + 0.5f - x) * (pxx + 0.5f - x) + (py + 0.5f - y) * (py + 0.5f - y)) - h;   // (c3tondo1) the round one, for the keys whose pressed picture is a circle
                if (i == SP_KEYG) d = cv_key(pxx + 0.5f - x, py + 0.5f - y, h);   // (c3nano1)
                float a = d < -t ? 0 : d <= 0 ? 0.85f : 0.85f * fmaxf(0, 1 - d / fade); a = a * a * a;
                if (a > 0.01f) cv_blend(&strip, pxx, py, cy, a);
            }
        }
        else if (i == SP_PALE) { static const uint8_t pa[4] = {212, 249, 234, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, pa); }   // (c3tacche1) the energy's ticks
        else if (i >= SP_SIGHT && i <= SP_SIGHTR) { static const uint8_t k[3][4] = {{255, 255, 255, 255}, {150, 208, 190, 255}, {232, 24, 28, 255}}; cv_sight(&strip, x, y, r, k[i - SP_SIGHT], i == SP_SIGHTM); }   // (c3storto2) Colour, Nanosuit, asked for
        else if (i == SP_AIMT) { static const uint8_t k[2][4] = {{225, 236, 233, 255}, {135, 210, 185, 255}}; cv_ring(&strip, x, y, r, fmaxf(1.f, r * 0.026f), k[dm_c3_icostyle && dm_c3_icostyle() == 1]); }   // (c3mira5)
        else if (i == SP_AIMC || i == SP_AIMN) { static const uint8_t k[2][4] = {{110, 215, 255, 255}, {135, 210, 185, 255}}; cv_ring(&strip, x, y, r, fmaxf(2, r * 0.07f), k[i - SP_AIMC]); }   // (c3cerchio1) Colour, Nanosuit
        else if (i == SP_SLID) cv_sliders(&strip, x, y, r, C_WHITE);   // (c3menutasti1)
        else if (i >= SP_LBL0 && i <= SP_LBL2) { static const uint8_t k[2][4] = {{0, 0, 0, 90}, {232, 245, 240, 255}}; float cp = h * C3H_CAP, tr = cp * 0.08f, x0 = x - ui_width(C3H_NAME[i - SP_LBL0], cp, tr) / 2;
            for (int q = 0; q < 8; q++) ui_text(&strip, x0 + 1.6f * cosf(q * 0.7854f), y + 1.6f * sinf(q * 0.7854f), C3H_NAME[i - SP_LBL0], cp, 0.35f, tr, k[0]);
            ui_text(&strip, x0, y, C3H_NAME[i - SP_LBL0], cp, 0.35f, tr, k[1]); }
        else if (i >= SP_CHVUW && i <= SP_CHVDB) { static const uint8_t k[4][4] = {{255, 255, 255, 255}, {135, 210, 185, 255}, {255, 255, 255, 255}, {70, 150, 255, 255}}; cv_chev(&strip, x, y, r, k[i - SP_CHVUW], i <= SP_CHVUM); }   // (c3salto1)
        else if (i >= SP_TLCAP && i <= SP_TLDN) {   // (c3unico4) its ground (Colour, Nanosuit, asked for), its edge (the same), its upper and lower part lit
            static const uint8_t k[8][4] = {{38, 48, 50, 255}, {0, 0, 0, 255}, {232, 24, 28, 255}, {255, 255, 255, 255}, {135, 210, 185, 255}, {240, 32, 36, 255}, {48, 170, 130, 255}, {50, 120, 240, 255}}; static const float rm[8] = {0, 0, 0, 0.024f, 0.055f, 0.065f, 0, 0};
            int q = i - SP_TLCAP; float hx = g_ov.sp[i][2], hy = g_ov.sp[i][3]; cv_tall(&strip, x, y, hx, hy, k[q], rm[q] * hx, i == SP_TLUP ? 1 : i == SP_TLDN ? 2 : 0, C3T_LINE); }
        else if (i == SP_SQCAP) { static const uint8_t k[4] = {38, 48, 50, 255}; cv_square(&strip, x, y, r, k, 0); }   // (c3occhio6)
        else if (i == SP_SQRIM || i == SP_SQRIMR) { static const uint8_t k[2][4] = {{255, 255, 255, 255}, {240, 32, 36, 255}}; cv_square(&strip, x, y, r, k[i - SP_SQRIM], r * (i == SP_SQRIM ? 0.024f : 0.065f)); }
        else if (i == SP_SDBLK) {   // the Nanosuit fire key's ground, shaded from top to bottom as the other keys'
            for (int yy = (int)(y - r) - 1; yy <= (int)(y + r) + 1; yy++) for (int xx = (int)(x - r) - 1; xx <= (int)(x + r) + 1; xx++) {
                float q = fmaxf(0.f, fminf(1.f, ((float)yy + 0.5f - y + r) / (2 * r))); uint8_t sh[4] = {(uint8_t)(52 - 36 * q), (uint8_t)(70 - 43 * q), (uint8_t)(72 - 43 * q), 255}; cv_blend(&strip, xx, yy, sh, r + 0.5f - hypotf((float)xx + 0.5f - x, (float)yy + 0.5f - y)); } }
        else if (i == SP_SDCAP) { static const uint8_t k[4] = {38, 48, 50, 255}; cv_disc(&strip, x, y, r, k); }   // its ground
        else if (i == SP_ORANGE) { static const uint8_t og[4] = {245, 140, 45, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, og); }   // (c3croce4) the wheel's dots: grenades, explosives
        else if (i == SP_BLUE) { static const uint8_t bl[4] = {70, 150, 255, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, bl); }   // (c3wmhex1) X in the weapon menu
        else if (i == SP_MINT) { static const uint8_t mi[4] = {135, 210, 185, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, mi); }   // (c3hudbar3) the theme icons' mint: the energy bar
        else if (i == SP_VIOLET) { static const uint8_t vi[4] = {175, 90, 255, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, vi); }   // (patch-c3hud3) solid violet: the air burst arrow
        else if (i >= SP_GREEN && i <= SP_GREY) { static const uint8_t k[4][4] = {{80, 220, 100, 255}, {255, 210, 40, 255}, {232, 24, 28, 255}, {120, 140, 160, 255}}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, k[i - SP_GREEN]); }
        else if (i == SP_BLACK || i == SP_WHITE || i == SP_ACCENT) { static const uint8_t k[4] = {0, 0, 0, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, i == SP_BLACK ? k : i == SP_WHITE ? C_WHITE : C_ACCENT); }
        else if (OV_CTLS[i].kind == OV_MENU) ov_menu_icon(&strip, &OV_CTLS[i], b);
        else if (OV_CTLS[i].kind == OV_BUTTON) cv_box(&strip, &OV_CTLS[i], b, fminf(b[2], b[3]) * 0.07f, C_WHITE);   // inset as the disc's 0.93
        else ov_circle(px, w, h + sh, x, y, r, 2.5f);
    }
}
typedef struct { float pos[4], uv[4], alpha; } ov_quad;
static void ov_draw(VkCommandBuffer cb, const ov_quad *q) { vkCmdPushConstants(cb, g_ov.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *q, q); vkCmdDraw(cb, 6, 1, 0, 0); }
static void ov_rect(VkCommandBuffer cb, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float alpha) {   // screen pixels, texels
    float W = (float)g_sext.width, H = (float)g_sext.height, tw = (float)g_ov.w, th = (float)(g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh);
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {u0 / tw, v0 / th, u1 / tw, v1 / th}, alpha}; ov_draw(cb, &q);
}
static void ov_sprite_wh(VkCommandBuffer cb, int i, float sx, float sy, float hw, float hh, float alpha) {   // nx2arm-c3: sprite i stretched to hw x hh screen pixels (half sizes of its texel box)
    float hx = g_ov.sp[i][2] + 3, hy = g_ov.sp[i][3] + 3;
    ov_rect(cb, sx - hw, sy - hh, sx + hw, sy + hh, g_ov.sp[i][0] - hx, g_ov.sp[i][1] - hy, g_ov.sp[i][0] + hx, g_ov.sp[i][1] + hy, alpha);
}
static void ov_sprite(VkCommandBuffer cb, int i, float sx, float sy, float r, float alpha) {   // sprite i centred on screen pixel (sx, sy), r screen pixels in half width
    float k = r / g_ov.sp[i][2], hx = g_ov.sp[i][2] + 3, hy = g_ov.sp[i][3] + 3;
    ov_rect(cb, sx - hx * k, sy - hy * k, sx + hx * k, sy + hy * k, g_ov.sp[i][0] - hx, g_ov.sp[i][1] - hy, g_ov.sp[i][0] + hx, g_ov.sp[i][1] + hy, alpha);
}
// The theme's sprites (overlay_layout.h ov_tsprite): the design's CSS pixels scaled by the window's height over the design's (and dm_overlay_scale), each at its
// offset from its control's centre. Decorations first, then each control in the table's order: a held button, d-pad direction or stick in its held sprite,
// a stick's knob where the finger has it (as far as the design lets it travel); the menu button last (ov_theme_menu), over everything
static void ov_tsp(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *s, float cx, float cy, float k, float alpha) {
    float W = (float)g_sext.width, H = (float)g_sext.height, x0 = cx + s->ox * k, y0 = cy + s->oy * k, x1 = x0 + s->w / t->scale * k, y1 = y0 + s->h / t->scale * k;
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {s->u / t->w, s->v / t->h, (s->u + s->w) / t->w, (s->v + s->h) / t->h}, alpha}; ov_draw(cb, &q);
}
static float ov_glow(int64_t t, int64_t now) {   // a held button's glow: bright at the press, fading to a steady one
    if (!t) return 0;
    float f = (float)(now - t) / OV_FLASH_NS; return f >= 1 ? 0.22f : 0.22f + 0.48f * (1 - f) * (1 - f);
}
// The frame rate counter: the game's frames shown per second, measured over half a second, with the chip's and the battery's temperature and the Vulkan driver
// in use, in a corner of the window (the pause menu's Counter and Style tabs, overlay_layout.h fpso_*: the rows, the corner, the colour, the outline or a dark block
// behind, the letters' size). The rows are put together from the characters of OV_FPS_CHARS on every present, so a changing number needs no upload. The characters are
// rasterized in the current size: three sets (the colour, red for a temperature too hot, black for the outline), wrapped into rows of the atlas
static struct {
    uint32_t code;
    char text[5];
    int advance;
} fps_glyph[sizeof OV_FPS_CHARS];
static int fps_glyph_count, fps_widest, fps_digit_width;

static void ov_fps_init_glyphs(void) {
    if (fps_glyph_count) return;
    const char *s = OV_FPS_CHARS;
    while (*s) {
        const char *start = s;
        int i = fps_glyph_count++;
        fps_glyph[i].code = pf_next(&s);
        memcpy(fps_glyph[i].text, start, s - start);
        int width = pf_width(dm_overlay_font(), fps_glyph[i].text);
        fps_glyph[i].advance = width;
        if (width > fps_widest) fps_widest = width;
        if (fps_glyph[i].code >= '0' && fps_glyph[i].code <= '9' && width > fps_digit_width) fps_digit_width = width;
    }
}
static int ov_fps_index(uint32_t code) {
    for (int i = 0; i < fps_glyph_count; i++) if (fps_glyph[i].code == code) return i;
    return -1;
}
static float ov_fps_cell(void) {   // the widest of both fonts (W: wider in the smooth one)
    static float u = -1; if (u < 0) { u = 0; for (int i = 0; i < fps_glyph_count; i++) if (ui_has(fps_glyph[i].text)) u = fmaxf(u, ui_width(fps_glyph[i].text, PF_CAP, 0) + 1); }
    return ceilf(fmaxf((float)fps_widest, u) * g_ov.gs) + 2 + 2 * g_ov.pad; }
static float ov_fps_adv(int i) {
    if (i < 0) return 0;
    uint32_t code = fps_glyph[i].code;
    if (ui_has(fps_glyph[i].text)) return ui_width((code >= '0' && code <= '9') || code == ' ' ? "0" : fps_glyph[i].text, (float)(PF_CAP * g_ov.gs), 0) * (code == ' ' ? 0.55f : 1.f);   // Crysis 3: the menu's letters
    int width = (code >= '0' && code <= '9') || code == ' ' ? fps_digit_width : fps_glyph[i].advance;
    return (float)width * g_ov.gs + 2;
}
static int ov_fps_key(int o) { int ol = fpso_outline(o); return fpso_colour(o) << 8 | fpso_size(o) << 4 | (ol >= FPSO_THIN ? ol : 0); }   // what the atlas holds (a change rasterizes it again: overlay_ready)
static void ov_fps_dims(uint32_t w, uint32_t h, int o) {   // the letters' scale for the size chosen, the outline's room and the atlas rows (g_ov.gs, pad, gl, cpr, gh)
    ov_fps_init_glyphs();
    int n = fps_glyph_count, base = (int)fmaxf(2, roundf(h * 0.022f / PF_CAP)), s = fpso_scale(base, fpso_size(o)), ol = fpso_outline(o);
    for (;; s--) {
        g_ov.gs = (uint32_t)s; g_ov.pad = ol >= FPSO_THIN ? (uint32_t)((ol - FPSO_NONE) * s) : 0; g_ov.cpr = (uint32_t)(w / ov_fps_cell());
        if (g_ov.cpr >= 1 || s <= 1) break;   // (a window too narrow for a single character: not seen)
    }
    if (!g_ov.cpr) g_ov.cpr = 1;
    g_ov.gl = (PF_CAP + 3) * g_ov.gs + 4 + 2 * g_ov.pad; g_ov.gh = g_ov.gl * ((3 * n + g_ov.cpr - 1) / g_ov.cpr);
}
static void ov_fps_glyphs(int o) {   // the characters into the rows under the panel
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh + g_ov.ph, g_ov.w, g_ov.gh};
    int n = fps_glyph_count, c = fpso_colour(o), pad = (int)g_ov.pad, gs = (int)g_ov.gs;
    const uint8_t ink[4] = {dm_is_c3() ? 230 : FPSO_RGB[c][0], dm_is_c3() ? 248 : FPSO_RGB[c][1], dm_is_c3() ? 241 : FPSO_RGB[c][2], 255}, black[4] = {0, 0, 0, 255};
    for (int id = 0; id < 3 * n; id++) {   // the colour, then the same characters in red (a temperature too hot: ov_fps), then in black
        const char *one = fps_glyph[id % n].text;
        float x = (id % (int)g_ov.cpr) * ov_fps_cell() + pad + 1 + g_ov.gs * 0.5f, cy = (id / (int)g_ov.cpr) * (float)g_ov.gl + g_ov.gl / 2.0f;
        if (ui_has(one)) { float cap = (float)(PF_CAP * gs);
            if (id < 2 * n) ui_text(&cv, x, cy, one, cap, 0, 0, id < n ? ink : C_HOT);
            else for (int q = 0; q < (pad ? 12 : 1); q++) ui_text(&cv, x + 0.8f * pad * cosf(q * 0.5236f), cy + 0.8f * pad * sinf(q * 0.5236f), one, cap, 0, 0, black);
            continue; }
        if (id < 2 * n) cv_text_px(&cv, x, cy, one, (int)g_ov.gs, id < n ? ink : C_HOT);
        else for (int dy = -pad; dy <= pad; dy += gs) for (int dx = -pad; dx <= pad; dx += gs) cv_text_px(&cv, x + dx, cy + dy, one, gs, black);   // the glyph's shape grown by pad texels every way: a glyph is a union of gs x gs blocks on the gs grid and pad a multiple of gs, so steps of gs give the same shape (7 x 7 draws for Thick, not (6 gs + 1)^2)
    }
}
__attribute__((weak)) int dm_counter_watts(void) { return -1; }   // (front_android.c: the battery's draw, hundredths of a watt; -1 not known)
__attribute__((weak)) void dm_counter_temps(int *soc, int *bat) { (void)soc; (void)bat; }   // (front_android.c / front_linux.c; absent in other builds)
static float ov_fps_len(const char *s, float k) { float w = 0; while (*s) w += ov_fps_adv(ov_fps_index(pf_next(&s))) * k; return w; }
static void ov_block(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha);
static float g_fps_ta = 1;   // the next texts' opacity (the counter's names)
static void ov_fps_text(VkCommandBuffer cb, int set, const char *s, float x, float y, float k) {   // a row's characters from the atlas' set (0 colour, 1 red, 2 black); (x, y): its top left
    int n = fps_glyph_count; float gy = (float)(g_ov.h + g_ov.sh + g_ov.ph), pd = (float)g_ov.pad * k;
    while (*s) {
        uint32_t code = pf_next(&s);
        int i = ov_fps_index(code);
        if (i < 0) continue;
        float left = x - pd;
        x += ov_fps_adv(i) * k;
        if (code == ' ') continue;
        int id = set * n + i; float u = (float)(id % (int)g_ov.cpr) * ov_fps_cell(), v = gy + (float)(id / (int)g_ov.cpr) * (float)g_ov.gl;
        ov_rect(cb, left, y - pd, left + ov_fps_cell() * k, y - pd + g_ov.gl * k, u, v, u + ov_fps_cell(), v + g_ov.gl, g_fps_ta);
    }
}
__attribute__((weak)) double dm_perf_period_ms(void) { return 0; }   // perf_android.c: the present period in force (the game's, or the adaptive step's when longer)
static int64_t g_fg_menu;   // the last time the pause menu was drawn (the game is held while it is open): an interval across it is no frame drop
static int fg_intervals(float *ms) {   // the graph's samples, newest first: the intervals (ms) between shown presents, at most FG_N; 0 when fewer than two presents
    uint64_t h = atomic_load_explicit(&g_fg_head, memory_order_acquire), ts[FG_N + 1]; int m = h > FG_N + 1 ? FG_N + 1 : (int)h, c = 0;
    for (int j = 0; j < m; j++) ts[j] = atomic_load_explicit(&g_fg_ts[(h - (uint64_t)m + (uint64_t)j) & 127], memory_order_relaxed);
    for (int j = m - 1; j >= 1 && c < FG_N; j--) {
        if (ts[j] <= ts[j - 1]) continue;
        uint64_t d = ts[j] - ts[j - 1]; if (d > 2000000000ull) break;   // a pause (the background, a long load): the history before it is not drawn
        if (g_fg_menu && ts[j - 1] <= (uint64_t)g_fg_menu && (uint64_t)g_fg_menu < ts[j]) continue;   // the interval the menu held the game in
        ms[c++] = (float)d / 1e6f;
    }
    return c;
}
static void ov_fps_blk(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha) { float bx = g_ov.sp[sp][0], by = g_ov.sp[sp][1]; ov_rect(cb, x0, y0, x1, y1, bx - 2, by - 2, bx + 2, by + 2, alpha); }
static void ov_fps_graph(VkCommandBuffer cb, float x0, float x1, float y0, float y1) {   // the bars (newest on the right, from the bottom up) over the target line; the area is y0..y1
    float ms[FG_N], tg = (float)dm_perf_period_ms(); int c = fg_intervals(ms);
    if (!(tg >= 4 && tg <= 100)) tg = 16.667f;
    float sw = (x1 - x0) / FG_N, gh = y1 - y0;
    for (int i = 0; i < c; i++) {
        float hh = fmaxf(1, fminf(ms[i], 3 * tg) / (3 * tg) * gh);
        ov_fps_blk(cb, ms[i] <= tg * 1.15f ? SP_GREEN : ms[i] <= tg * 1.6f ? SP_AMBER : SP_RED, x1 - (i + 1) * sw, y1 - hh, x1 - i * sw, y1, 0.95f);
    }
    ov_fps_blk(cb, SP_GREY, x0, y1 - 1, x1, y1, 0.35f);   // (a baseline: the graph's extent shows before it has filled)
    float t = fmaxf(1, gh * 0.025f), ly = y1 - gh / 3;   // (the target at a third of the height: the tallest bar is 3 x the target)
    ov_fps_blk(cb, SP_GREY, x0, ly - t / 2, x1, ly + t / 2, 0.85f);
}
int dm_c3_dlook_state(void) __attribute__((weak));   // (c3lookrow1) c3_cam.c
int dm_is_c3(void);
int dm_c3_high_map(float m[4]) __attribute__((weak));   // front_android.c: the high minimap's rectangle in the window
static float ov_c3_beside_map(int o, float W) {   // (c3mappa1) the counter in the top left corner with the minimap there: beside it, not on it
    float m[4]; return fpso_pos(o) == 0 && dm_c3_high_map && dm_c3_high_map(m) ? m[2] * W : 0;
}
static void ov_fps(VkCommandBuffer cb, int64_t now) {   // one value a row: FPS, then the chip's and the battery's temperature where the device gives them, the driver
    static uint64_t n0, displayed0;
    static int64_t t0;
    static int fps = -1, display_fps = -1, was_measured = -1, ms10 = -1;   // (ms10: the average frame time over the same window, tenths of a millisecond)
    uint64_t n = atomic_load(&g_fps_frames);
    int measured = framegen_display_clock();
    if (measured != was_measured) { t0 = 0; was_measured = measured; }
    uint64_t displayed = measured ? g_real_displayed + g_generated_displayed : g_real_presented + g_generated_presented;
    if (!t0 || now - t0 >= 500000000ll) {
        double seconds = (now - t0) / 1e9;
        if (!t0 || seconds > 2) fps = display_fps = ms10 = -1;
        else {
            fps = (int)((n - n0) / seconds + 0.5);
            ms10 = n > n0 ? (int)(seconds * 10000.0 / (double)(n - n0) + 0.5) : -1;
            display_fps = displayed > displayed0 ? (int)((displayed - displayed0) / seconds + 0.5) : -1;
        }
        t0 = now; n0 = n; displayed0 = displayed;
    }
    int o = dm_fps_opts(), want = fpso_rows(o);
    char rows[8][32]; int nr = 0, hot[8] = {0};
    if (want & FPSO_FPS) {
        if (dm_framegen_enabled()) {
            const char *render = TR("RENDER", "渲染");
            const char *output = measured ? TR("DISPLAY", "显示") : TR("PRESENT", "提交");
            if (fps < 0) snprintf(rows[nr++], 32, "%s --", render); else snprintf(rows[nr++], 32, "%s %d", render, fps);
            if (display_fps < 0) snprintf(rows[nr++], 32, "%s --", output); else snprintf(rows[nr++], 32, "%s %d", output, display_fps);
        } else if (fps < 0) snprintf(rows[nr++], 32, "FPS --");
        else if (ms10 >= 0 && ms10 < 10000) {   // the frame time in brackets after the FPS; the row is red when the frame runs over the profile budget (1000 / pin ms) (pin 30 / 40 / 60; no pin: 30)
            const char *pe = getenv("DM_FPS_PIN"); int pin = pe ? atoi(pe) : 0; if (pin != 40 && pin != 60) pin = 30;
            hot[nr] = 0;   // (no red on the FPS row: it was a nuisance)
            snprintf(rows[nr++], 32, "FPS %d (%d.%d)", fps > 999 ? 999 : fps, ms10 / 10, ms10 % 10);
        } else snprintf(rows[nr++], 32, "FPS %d", fps > 999 ? 999 : fps);
    }
    int soc = -1000, bat = -1000; if (want & (FPSO_SOC | FPSO_BAT)) dm_counter_temps(&soc, &bat);   // the fronts: the chip's hottest CPU / GPU zone and the battery, whole degrees C (-1000: not known)
    // red from where it is dangerously hot: the chip at 80 C (phones throttle hard in the high 80s), the battery at 45 C (Android's warnings and charging limits)
    if ((want & FPSO_SOC) && soc > -100 && soc < 1000) { hot[nr] = soc >= 80; snprintf(rows[nr++], 32, "SOC %dC", soc); }
    if ((want & FPSO_BAT) && bat > -100 && bat < 1000) { hot[nr] = bat >= 45; snprintf(rows[nr++], 32, "BAT %dC", bat); }
    if ((want & FPSO_BAT) && dm_counter_watts() >= 0) { int w100 = dm_counter_watts(); hot[nr] = w100 >= 1200; snprintf(rows[nr++], 32, "PWR %d.%dW", w100 / 100, w100 / 10 % 10); }   // the phone's draw under the BAT row
    if (nr && dm_c3_dlook_state) {   // (c3lookrow1) the user: whether the direct look works or the finger is on the gyroscope (the old way). With the counter only; red: OFF. DM_C3_LOOK_ROW=1: shown (a test of ours, off for the others)
        static int lr = -1; if (lr < 0) { const char *e = getenv("DM_C3_LOOK_ROW"); lr = e && atoi(e) > 0; }
        int st = lr ? dm_c3_dlook_state() : 0; if (lr && dm_is_c3()) { hot[nr] = st != 1; snprintf(rows[nr++], 32, "%s", st == 1 ? "VIEW ON" : "VIEW OFF"); }
    }
    if (want & FPSO_DRV) snprintf(rows[nr++], 32, "%s", g_vk_driver);
    int gr = (want & FPSO_GRAPH) != 0;   // the frame-time graph under the rows: as wide as the block, at least 24 digits, 2.5 text lines high
    if (!nr && !gr) return;
    if (dm_is_c3() && nr && !gr) {   // the user: smaller, the same entries: one line on a slim ground with the keys' cut corners, the names dimmer than the values
        float W = (float)g_sext.width, H = (float)g_sext.height, kk = H * 0.0165f / (float)(PF_CAP * g_ov.gs), cap = H * 0.0165f, sp = cap * 1.15f, len = 0, beside = ov_c3_beside_map(o, W); char a[32];
        for (int pass = 0; pass < 2; pass++) {
            if (pass && beside > 0) { float f = fmaxf(0.85f, fminf(1.f, (W * 0.365f - H * 0.012f - beside) / (len + sp * 1.7f))); kk *= f; cap *= f; sp *= f; len *= f; }   // between the minimap and the weapon at the top: a little smaller if it does not fit
            float bw = len + sp * 1.7f, bh = cap * 2.05f, m = H * 0.012f, x0 = fpso_pos(o) & 1 ? W - m - bw : m + beside, y0 = fpso_pos(o) & 2 ? H - m - bh : m, x = x0 + sp * 0.85f;
            if (pass) { float c = bh * 0.30f; for (float y = 0; y < bh; y += 1.f) { float l = fmaxf(0.f, y - (bh - c)), r = fmaxf(0.f, c - y); ov_block(cb, SP_BLACK, x0 + l, y0 + y, x0 + bw - r, y0 + y + 1.f, 0.52f); } }
            for (int r = 0; r < nr; r++) {
                const char *v = strchr(rows[r], ' '); int n = v ? (int)(v - rows[r]) : 0; snprintf(a, sizeof a, "%.*s", n, rows[r]); v = v ? v + 1 : rows[r]; float gap = n ? cap * 0.42f : 0;
                if (!pass) { len += ov_fps_len(a, kk) + gap + ov_fps_len(v, kk) + (r ? sp : 0); continue; }
                float ty = y0 + bh / 2 - (float)g_ov.gl * kk / 2 + (float)g_ov.pad * kk;
                if (r) x += sp;
                g_fps_ta = 0.60f; ov_fps_text(cb, 0, a, x, ty, kk); g_fps_ta = 1; x += ov_fps_len(a, kk) + gap;
                ov_fps_text(cb, hot[r] ? 1 : 0, v, x, ty, kk); x += ov_fps_len(v, kk);
            }
        }
        return;
    }
    float W = (float)g_sext.width, H = (float)g_sext.height, k = W / g_ov.w, ch = (float)(g_ov.gl - 2 * g_ov.pad) * k, m = H * 0.02f, pad = ch * 0.2f, lh = ch * 1.1f;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1], wmax = 0;
    for (int r = 0; r < nr; r++) wmax = fmaxf(wmax, ov_fps_len(rows[r], k));
    float bw = ch * 0.5f + wmax, bh_t = nr ? 2 * pad + ch + (nr - 1) * lh : pad, gh = 0, gw = 0;
    if (gr) {   // the graph: 24 digits wide, but at most a quarter of the window (the letters of a large size grow, the graph does not), its height in proportion (2.5 text lines at 24 digits)
        float full = 24 * ov_fps_adv(ov_fps_index('0')) * k, f = fminf(1, W * 0.25f / full); gw = full * f; gh = 2.5f * lh * f;
        bw = fmaxf(bw, ch * 0.5f + gw);
    }
    float bh = bh_t + (gr ? gh + pad : 0), left = fpso_pos(o) & 1 ? W - m - bw : m + ov_c3_beside_map(o, W), top = fpso_pos(o) & 2 ? H - m - bh : m;   // the block, in its corner
    int ol = fpso_outline(o);
    if (ol == FPSO_BOX) ov_rect(cb, left, top, left + bw, top + bh, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
    float gx0 = fpso_pos(o) & 1 ? left + bw - ch * 0.25f - gw : left + ch * 0.25f, gx1 = gx0 + gw;   // (the graph in the block's corner side)
    if (ol != FPSO_BOX && gr) ov_rect(cb, gx0, top + bh_t, gx1, top + bh_t + gh, bx - 2, by - 2, bx + 2, by + 2, 0.45f);   // (without the block: a backdrop for the bars alone)
    for (int pass = ol >= FPSO_THIN ? 0 : 1; pass < 2; pass++)   // the outline (the black set: the glyphs grown by 1, 2 or 3 font texels) under the colour
        for (int r = 0; r < nr; r++) {
            float x = fpso_pos(o) & 1 ? left + bw - ch * 0.25f - ov_fps_len(rows[r], k) : left + ch * 0.25f, y = top + pad + r * lh;   // (the right corners: the rows end at the block's right edge)
            ov_fps_text(cb, pass ? (hot[r] ? 1 : 0) : 2, rows[r], x, y, k);
        }
    if (gr) ov_fps_graph(cb, gx0, gx1, top + bh_t, top + bh_t + gh);
}
static float ov_band_h(float W, float H) { float y0, bh; return ov_band(W, H, &y0, &bh) ? bh : H; }   // the gamepad's window height (overlay_layout.h ov_band)
int dm_c3_energy(void) __attribute__((weak));   // (patch-c3en2) loader.c: the suit's energy 0..100, -1 not known
#define DM_C3_EN_LOW 25   // (patch-c3en3) below this energy (percent) the cloak's button blinks
static int g_c3_drawedit;   // (patch-c3sep2) ov_render: the layout editor is open (the usa control is drawn only there)
int dm_c3_ctx_set(void) __attribute__((weak));   // (loader.c: 2 = the weapon customisation menu)
static void ov_c3_hexkey(VkCommandBuffer cb, float x, float y, float R, int col, int pressed, float a, char L);   // (c3wmhex1)
static void ov_c3_line(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float lw, float a);   // (c3giro1, below)
static void ov_c3_wicon(VkCommandBuffer cb, float x, float y, float w, float h, int bow);   // (c3menu3, below)
static int ov_c3_own(const ov_ctl *c);   // (c3giro1, below)
static int ov_c3_reload_low(void) {   // (c3reload1) the clip is a quarter full or less and the reserve has more: the reload key (Y) blinks. (c3fermo1) the user: off (the counter turns red already); DM_C3_RELOAD_BLINK=1: on
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_RELOAD_BLINK"); on = e && atoi(e) > 0; }
    int dm_c3_ammo(int *, int *, int *, int *) __attribute__((weak)); int cl, sz, rs, wp;
    if (!on || !dm_c3_ammo || !dm_c3_ammo(&cl, &sz, &rs, &wp)) return 0;
    return sz > 0 && rs > 0 && cl >= 0 && cl * 4 <= sz && cl < sz;
}
// (c3giro4) the explosives key (the d-pad's Right: grenades, C4, JAW in turn): the theme draws only its key cap; its icon (the launcher over the C4) is queued here
// and drawn once the procedural texture is bound again (ov_c3_expl_icons). DM_C3_EXPL_ICON=0: the theme's own icon
static float g_xq[8][4]; static int g_xn;
static int ov_c3_isexpl(const ov_ctl *c) { static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_EXPL_ICON"); on = !(e && !strcmp(e, "0")); } return on && dm_is_c3() && c->kind == OV_BUTTON && c->btn == DM_BTN_RIGHT; }   // (c3giro5: Right selects the explosives, Left the fire mode)
static void ov_c3_expl_q(float x, float y, float d, float a) { if (g_xn < 8) { g_xq[g_xn][0] = x; g_xq[g_xn][1] = y; g_xq[g_xn][2] = d; g_xq[g_xn][3] = a; g_xn++; } }
static float g_carq[C3_CAR_N][4]; static int g_carn[C3_CAR_N], g_carqn;   // (c3auto) the vehicle pad's pictures, drawn over the key caps once the procedural texture is bound again
static int ov_c3_wmhex_key(const ov_ctl *c) {   // (c3wmhex2, DM_C3_WM_HEX=0 off) A/B/X/Y in the weapon customisation menu (set 2): coloured hexagons
    static int hx = -1; if (hx < 0) { const char *e = getenv("DM_C3_WM_HEX"); hx = !(e && !atoi(e)); }
    int bt = c->kind == OV_BUTTON ? (int)c->btn : 0;
    int dm_c3_ed_arma(void) __attribute__((weak)); int ed = dm_c3_ed_arma ? dm_c3_ed_arma() : -1;   // (c3editor2) the pad the editor shows, not the one in use
    return hx && (ed >= 0 ? ed : dm_c3_ctx_mask() != ~0u && dm_c3_ctx_set && dm_c3_ctx_set() == 2) && (bt == DM_BTN_A || bt == DM_BTN_B || bt == DM_BTN_X || bt == DM_BTN_Y);
}
static uint32_t ov_c3_wheel_ask(uint64_t btn);   // (c3wheelask1, below)
static int ov_c3_symkey(VkCommandBuffer cb, const ov_theme *t, const ov_ctl *c, float x, float y, float k, int pr, float ask, float alpha) {   // ask: how lit a key the game asks for is   // (c3simboli1) A, B, ZL and the tabs' L and R in the menus: the key's cap with a tick, the way back, a lens, left or right (devtools/c3_menu_symbols.py), as the game's bottom line shows them. 0: its letter
    int g = c->kind == OV_BUTTON && dm_c3_menu_sym && t->layout == 1 && t->w == 2048 && t->h >= 3336 && (dm_c3_ctx_mask() != ~0u || c->btn == DM_BTN_Y) ? dm_c3_menu_sym((uint32_t)c->btn) : 0; if (!g) return 0;
    ov_tsprite cap = {0, -1, OVT_IDLE, pr ? 746 : 700, pr ? 2092 : 1620, 184, 184, 0, 0}, p = {0, -1, OVT_IDLE, 1336 + 142.f * (float)(g - 1), 3068, 140, 140, 0, 0}; cap.ox = cap.oy = -92.f / t->scale; p.ox = p.oy = -70.f / t->scale;
    if (g >= 6) { p.u = 1336 + 126.f * (float)(g - 6); p.v = 3211; p.w = p.h = 124; p.ox = p.oy = -62.f / t->scale; }   // (the go on sign and the suit's packages, under the others)
    if (g == 3) k *= 172.f / 184;   // (ZL's own key is that much smaller)
    ov_tsp(cb, t, &cap, x, y, k, alpha); if (ask > 0 && !pr) { cap.u = 746; cap.v = 2092; ov_tsp(cb, t, &cap, x, y, k, ask); } ov_tsp(cb, t, &p, x, y, k, alpha); return 1;
}
// (c3rosso2) the user: every key the game asks for beats in red (the lit look is also a pressed key's, and out of the corner of the eye it was missed). The lit key in red is at
// 1712, 2452 of the phone skins' sheets (184 pixels), the melee picture alone at 1900, 2360
static int g_redline;   // the red goes over a picture that is one with its key: its edge alone
static int ov_c3_shaded(const ov_theme *t) { return !g_redline && t && t->layout == 1 && t->w == 2048 && t->h >= 3336; }
static int ov_c3_edge(VkCommandBuffer cb, const ov_theme *t, int blue, float x, float y, float d, float alpha) {   // d: the key's sprite's side on screen; 0: a sheet without it. blue: devtools/c3_hand_edge.py
    if (t->layout != 1 || t->w != 2048 || t->h < (blue ? 3048 : 2640)) return 0;
    ov_tsprite m = {0, -1, OVT_HELD, blue ? 1840 : 1712, blue ? 2864 : 2452, 184, 184, 0, 0}; if (ov_c3_shaded(t)) { m.u = blue ? 768 : 0; m.v = 3064; }   // (devtools/c3_red_shade.py)
    m.ox = m.oy = -92.f / t->scale; if (cb) ov_tsp(cb, t, &m, x, y, d * t->scale / 184.f, alpha); return 1;
}
static int ov_c3_redcap(VkCommandBuffer cb, const ov_theme *t, float x, float y, float d, float alpha) { return ov_c3_edge(cb, t, 0, x, y, d, alpha); }
static int ov_c3_nano(void);
// The user: the visor's key on the high minimap should look one with it: the binoculars alone, under the stance man, of the HUD's own light (devtools/c3_map_visor.py: two texels a point of a
// picture 1080 high), pale green or, with an alien weapon in hand, light blue as the HUD is then. Their place is counted from the stance man's lower right corner, which loader.c follows whatever
// the Safe Area and the picture's shape. Asked for, a red light beats behind them, as on the other keys. 0: the caller draws the key as before (a sheet without them, the minimap not shown or
// moved the old way, or the binoculars open: then the key that closes them is as big as on the pad)
static int ov_c3_mapvisor(VkCommandBuffer cb, const ov_theme *t, int pressed, float ask) {
    int dm_c3_map_corner(float c[3]) __attribute__((weak)), dm_c3_visor_open(void) __attribute__((weak)), dm_c3_hud_blue(void) __attribute__((weak)), dm_c3_hudsz(void) __attribute__((weak));
    float c[3], r[4]; if (t->layout != 1 || t->w != 2048 || t->h < 3344 || !dm_c3_high_map || !dm_c3_high_map(r) || !dm_c3_map_corner || (dm_c3_visor_open && dm_c3_visor_open()) || !dm_c3_map_corner(c)) return 0;
    dm_picture_rect(r); if (r[2] <= 0 || r[3] <= 0) { r[0] = r[1] = 0; r[2] = r[3] = 1; }
    float W = (float)g_sext.width, H = (float)g_sext.height, pt = r[3] * H / 1080 * (dm_c3_hudsz ? (float)dm_c3_hudsz() : 80.f) / 80, k = t->scale * pt / 2;
    float x = (r[0] + c[0] * r[2]) * W - 12.5f * pt, y = (r[1] + c[1] * r[3]) * H + (27 - 12.5f * (c[2] + 0.2255f)) * pt;   // (c[2]: how the minimap leans; the pictures are drawn for -0.2255)
    ov_tsprite g = {0, -1, OVT_IDLE, 1192, 3064, 144, 144, 0, 0}, m = {0, -1, OVT_IDLE, dm_c3_hud_blue && dm_c3_hud_blue() ? 1076 : 960, 3064, 112, 112, 0, 0}; g.ox = g.oy = -72.f / t->scale; m.ox = m.oy = -56.f / t->scale;
    if (ask > 0) ov_tsp(cb, t, &g, x, y, k, ask);
    ov_tsp(cb, t, &m, x, y, k * (pressed ? 1.14f : 1.f), 1.f); return 1;
}
static int ov_c3_aimbare(const ov_theme *t, const ov_ctl *c) {   // (c3mira1) the user: the aim key near the middle of the screen, its frame showed too much: the sight alone. DM_C3_AIM_BARE=0: in its key as before
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_AIM_BARE"); on = !(e && !atoi(e)); }
    return on && dm_is_c3() && c->kind == OV_BUTTON && c->btn == DM_BTN_ZL && t->layout == 1 && t->w == 2048 && t->h >= 2640 && !(dm_c3_car_pad() && ov_c3_car(c) >= 0);
}
static int ov_c3_redask(VkCommandBuffer cb, const ov_theme *t, int ctl, int xp, float x, float y, float kc, float pz, float rest) {   // key ctl asked for: its rest look (rest: its opacity), the red key beating (pz), its picture over it. 0: the caller draws it as before
    const ov_tsprite *f = NULL; int n = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ctl && t->sp[j].state == OVT_IDLE) { if (!f) f = &t->sp[j]; n++; }
    if (!f || !ov_c3_redcap(VK_NULL_HANDLE, t, 0, 0, 0, 0)) return 0;
    float d = f->w / t->scale * kc;
    if (n == 1) {   // the picture and its key are one sprite
        int rs = !strcmp(OV_LAYOUTS[t->layout][ctl].name, "rs"), jb = !strcmp(OV_LAYOUTS[t->layout][ctl].name, "b"); float mw = rs ? 140.f : 184.f;
        if (rs || jb) { ov_tsprite m = {ctl, -1, OVT_IDLE, rs ? 1900 : 1524, rs ? 2360 : 2452, mw, mw, 0, 0}; m.ox = m.oy = -mw / 2 / t->scale;   // their pictures alone
            ov_tsp(cb, t, f, x, y, kc, rest); ov_c3_edge(cb, t, 0, x, y, d * (rs ? 1.12f : 1.f), pz);   // (c3rosso1) the user: red for the silent kill too: light blue was hard to see down there; on the hand it stays light blue
            ov_tsp(cb, t, &m, x, y, d * (rs ? 0.72f : 1.f) * t->scale / mw, pz); return 1; }
        ov_tsp(cb, t, f, x, y, kc, 1.f); g_redline = 1; ov_c3_redcap(cb, t, x, y, d * 1.05f, pz); g_redline = 0; return 1;
    }
    ov_tsp(cb, t, f, x, y, kc, rest); ov_c3_redcap(cb, t, x, y, d, pz);
    if (!xp) { int k = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ctl && t->sp[j].state == OVT_IDLE && k++) ov_tsp(cb, t, &t->sp[j], x, y, kc, 1.f); }
    return 1;
}
static float ov_c3_detbeat(void) {   // (c3det4) the user: the C4's blink was too insistent: slow (2.4 s) and never more than half red
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return 0.45f * (0.5f - 0.5f * cosf((float)(fmod((double)ts.tv_sec + ts.tv_nsec / 1e9, 2.4) / 2.4 * 6.283185307)));
}
// a heavy gun in use: the melee key shows it (tear it off its mount) and Y the way out (let it go), instead of the fist and the reload arrow (devtools/c3_heavy_gun_icon.py). 0: as always
static int ov_c3_nano(void);
static int ov_c3_gunkey(VkCommandBuffer cb, const ov_theme *t, int rs, float x, float y, float kc, int pr, int ask, float pz, float alpha) {
    int dm_c3_gun_keys(void) __attribute__((weak)); int g = dm_c3_gun_keys ? dm_c3_gun_keys() : 0;
    if (!g || (rs && g != 1) || !ov_c3_nano() || t->layout != 1 || t->w != 2048 || t->h < 3060) return 0;
    if (rs) ask = 1;   // the user: red as long as the gun can be torn off, on this key alone
    float k = kc * (rs ? 60.f / 81.f : 1.f), off = rs ? 0.f : 10.f / t->scale * k;   // (the melee key's tile is smaller; Y's picture clear of the small letter)
    ov_tsprite cap = {0, -1, OVT_IDLE, pr ? 746 : 700, pr ? 2092 : 1620, 184, 184, 0, 0}, p = {0, -1, OVT_IDLE, rs ? 1515 : 1374, 2884, 140, 140, 0, 0}; cap.ox = cap.oy = -92.f / t->scale; p.ox = p.oy = -70.f / t->scale;
    ov_tsp(cb, t, &cap, x, y, k, pr ? 1.f : alpha); if (ask && !pr) ov_c3_redcap(cb, t, x, y, 184.f / t->scale * k, pz);
    ov_tsp(cb, t, &p, x + off, y + off, k, pr || ask ? 1.f : alpha); return 1;
}
// (c3avanti2) the user: in a scene the one key left is "go on" (Y skips it), not the reload; for as long as the scene lasts, under the finger too. Its key, its place and its small letter as in play
static int ov_c3_scenekey(VkCommandBuffer cb, const ov_theme *t, float x, float y, float k, int pr, float ask, float alpha) {
    int dm_c3_scene(void) __attribute__((weak)); if (!dm_c3_scene || t->layout != 1 || t->w != 2048 || t->h < 3336 || !dm_c3_scene()) return 0;
    float off = 10.f / t->scale * k;   // (clear of the small letter, as the reload's)
    ov_tsprite cap = {0, -1, OVT_IDLE, pr ? 746 : 700, pr ? 2092 : 1620, 184, 184, 0, 0}, p = {0, -1, OVT_IDLE, 1336, 3211, 124, 124, 0, 0}; cap.ox = cap.oy = -92.f / t->scale; p.ox = p.oy = -62.f / t->scale;
    ov_tsp(cb, t, &cap, x, y, k, pr ? 1.f : alpha); if (ask > 0 && !pr) ov_c3_redcap(cb, t, x, y, 184.f / t->scale * k, ask);
    ov_tsp(cb, t, &p, x + off, y + off, k, pr || ask > 0 ? 1.f : alpha); return 1;
}
static int g_scn; static float g_scn_a = -1;   // (c3scena1) a scene, no finger down: only the Y key is drawn; its opacity now, -1: none
static void ov_theme_draw(VkCommandBuffer cb, const ov_theme *t, float alpha) {   // (alpha: the player's opacity; each control at its own size factor)
    uint32_t dm_c3_hint_mask(void); uint32_t c3hm = dm_c3_hint_mask();   // (patch-c3hint)
    static int soft = -1; if (soft < 0) { const char *e = getenv("DM_C3_SOFT"); soft = !(e && !strcmp(e, "0")); }   // (patch-c3pop4) a soft pulse instead of the hard blink; DM_C3_SOFT=0: as before
    float pz = 1; if (soft) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9; pz = 0.5f - 0.5f * cosf((float)(fmod(tt, 1.2) / 1.2 * 6.283185307)); }   // 0 → 1 → 0 every 1.2 s
    uint32_t c3cm = dm_c3_ctx_mask();   // (patch-c3ctx1) the pad of the moment
    // (patch-c3ctx4) on a context's pad (menus, weapon menu, films) a control the theme has a plain look for (letters, arrows) shows that one
    unsigned char c3plain[OV_N]; for (int i = 0; i < OV_N; i++) c3plain[i] = 0;
    if (c3cm != ~0u) for (int j = 0; j < t->n; j++) if (t->sp[j].state == OVT_PLAIN && t->sp[j].ctl >= 0 && t->sp[j].ctl < OV_N) c3plain[t->sp[j].ctl] = 1;
    float W = (float)g_sext.width, H = (float)g_sext.height, k = ov_band_h(W, H) / t->dh * dm_overlay_scale(), b[4]; const ov_ctl *L = OV_LAYOUTS[t->layout];
    for (int j = 0; j < t->n; j++) if (t->sp[j].state == OVT_DECOR) { const ov_ctl *c = &L[t->sp[j].ctl]; if (g_scn || ov_off(c) || !ov_c3_ctx_shows(c, c3cm)) continue; ov_box(c, W, H, b); ov_tsp(cb, t, &t->sp[j], b[0], b[1], k * ov_cscale(c), alpha); }
    int dm_c3_wm_group(uint32_t btn) __attribute__((weak));   // (patch-c3wm1) the weapon menu: a button's group drawing instead of its letter (loader.c)
    const ov_tsprite *c3g[7] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL}; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl >= OV_N + 5 && t->sp[j].ctl <= OV_N + 10) c3g[t->sp[j].ctl - OV_N - 4] = &t->sp[j];
    int dm_c3_running(void) __attribute__((weak)); int run_ring = 0;   // (patch-c3skin3) running and the theme has the left stick's "run" sprite: it replaces the hidden L3 that showed the run
    if (dm_c3_running && dm_c3_running()) for (int j = 0; j < t->n; j++) if (t->sp[j].state == OVT_RUN) { run_ring = 1; break; }
    int dm_c3_hub(int *item) __attribute__((weak)); int hub_it, hub_on = !g_c3_drawedit && dm_c3_hub && dm_c3_hub(&hub_it) != 0;   // (patch-c3hub1) the gear has + and −
    int whl = !g_c3_drawedit && ov_c3_wheel_ctl(L) != NULL; uint32_t whl_arrows = 0, whl_bits = 0;   // (patch-c3wheel1) the wheel shown, and the buttons shown on the pad (patch-c3wsel1: any)
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && !ov_off(&L[i])) whl_arrows |= (uint32_t)L[i].btn;
    { int wc[OV_C3_WHEEL_N], wn = whl ? ov_c3_wheel_list(wc) : 0; for (int i = 0; i < wn; i++) if (wc[i] >= 0) whl_bits |= ov_c3_wheel_ask(L[wc[i]].btn); }   // (c3wheelask1: the weapon menu counts as Minus)   // the Switch buttons in the wheel
    for (int i = 0; i < OV_N; i++) {
        // patch-c3run7 (NxBridge): L3 nascosto appare (premuto) solo mentre la corsa automatica lo tiene premuto (front_android.c DM_RUN_AT)
        // patch-c3hint (NxBridge): un tasto che il gioco chiede (loader.c dm_c3_hint_mask) lampeggia premuto, piu' grande e opaco, anche se nascosto
        if (dm_overlay_gone && dm_overlay_gone(t->layout, i)) continue;   // (patch-c3gone1) in the wheel, or gone from the game's pad: not drawn, in play nor in the editor
        const ov_ctl *c = &L[i]; uint32_t hm = c3hm & (c->kind == OV_DPAD ? (uint32_t)(DM_BTN_LEFT | DM_BTN_UP | DM_BTN_RIGHT | DM_BTN_DOWN) : (c->kind == OV_BUTTON ? (uint32_t)c->btn : 0u));
        if (g_scn && !(c->kind == OV_BUTTON && c->btn == DM_BTN_Y)) continue;   // (c3scena1)
        float pzd = pz;   // (c3det4) this key's beat
        if (dm_is_c3() && dm_c3_car_pad() && ov_c3_car(c) >= 0) {   // (c3auto) a vehicle's key: the face keys' cap (lit while pressed, pulsing while the game asks for it) and its own picture
            if (ov_off(c)) continue; int pr = dm_overlay_pressed(i, 0) != 0, ask = hm && !pr; const ov_tsprite *ci = NULL, *ch = NULL;
            for (int q = 0; q < 2 && !ci; q++) for (int a = 0; a < OV_N && !(ci && ch); a++) if (L[a].kind == OV_BUTTON && L[a].btn == (q ? DM_BTN_A : DM_C3_BTN_USE)) for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == a) { if (t->sp[j].state == OVT_IDLE && !ci) ci = &t->sp[j]; else if (t->sp[j].state == OVT_HELD && !ch) ch = &t->sp[j]; }   // (c3auto2) the hand's caps: both without a picture. The crouch key's lit one has its two arrows on it, and they showed under the vehicle's picture while pressed. (A sheet without the hand, the tablet's: the crouch key's, as before)
            if (!ci) continue; if (!ch) ch = ci;
            float kq = k * ov_cscale(c);   // (c3fermo1) asked for: the red alone beats, the key stays its size
            ov_box(c, W, H, b);
            ov_tsp(cb, t, pr ? ch : ci, b[0], b[1], kq, pr ? 1.f : alpha); if (ask && !ov_c3_redcap(cb, t, b[0], b[1], ci->w / t->scale * kq, pz)) ov_tsp(cb, t, ch, b[0], b[1], kq, pz);
            if (g_carqn < C3_CAR_N) { float *q = g_carq[g_carqn]; q[0] = b[0]; q[1] = b[1]; q[2] = ci->w / t->scale * kq / 2; q[3] = pr || ask ? 1.f : alpha; g_carn[g_carqn++] = ov_c3_car(c); }
            continue;
        }
        if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_USE && !g_c3_drawedit) continue;   // (patch-c3sep2) the USA hand's place: the pop-up draws there
        { int cross = dm_c3_act ? dm_c3_act() == 0 : 1;   // (c3croce2) the cross draws its own round centre (c3menu1: the menu's Actions row, live)
          if (cross && whl && c3cm == ~0u && c->kind == OV_BUTTON && c->btn == DM_C3_BTN_WHEEL) continue; }
        if (c3cm != ~0u && ov_c3_arrow(c)) hm = 0;   // (patch-c3sep2) in a menu the asked arrow shows on the d-pad, not as a button of its own
        if (c3cm == ~0u && whl) {   // (patch-c3wheel1) the wheel shown: an asked Up, Left or Right whose own arrow is hidden pulses on the wheel, not on a hidden button
            uint32_t wd = whl_bits;   // (patch-c3wsel1) the wheel's buttons: asked, they pulse on the wheel, not on their hidden button
            if ((c->kind == OV_BUTTON && ov_off(c) && (c->btn & wd)) || (c->kind == OV_DPAD && ov_off(c))) hm &= ~wd;
            if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_WHEEL) hm = c3hm & wd & ~whl_arrows;
        }
        { int dm_c3_det_step(void) __attribute__((weak)); if (c->kind == OV_BUTTON && c->btn == DM_BTN_ZL && c3cm == ~0u && dm_c3_det_step && dm_c3_det_step() == 2) { if (!hm && soft) pzd = ov_c3_detbeat(); hm |= DM_BTN_ZL; } }
        { int dm_c3_heavy(void) __attribute__((weak)), dm_c3_gun_keys(void) __attribute__((weak));   // (c3mitra2) a heavy gun in hands: Y lets it go; it blinks softly, as the C4's; on its mount only the key that tears it off is red
          if (c->kind == OV_BUTTON && c->btn == DM_BTN_Y && c3cm == ~0u) { int hv = soft && dm_c3_heavy ? dm_c3_heavy() : 0; if (dm_c3_gun_keys && dm_c3_gun_keys() == 1) hm &= ~DM_BTN_Y; else if (hv == 1) { if (!hm) pzd = ov_c3_detbeat(); hm |= DM_BTN_Y; } else if (!hv && ov_c3_reload_low()) hm |= DM_BTN_Y; } }
        float pz = pzd;
        { int dm_c3_jcswipe_on(void) __attribute__((weak));   // (c3jcs8) the user: the one jump / crouch key blinks when the game asks for the crouch too (its own key is hidden)
          if (c->kind == OV_BUTTON && c->btn == DM_BTN_B && c3cm == ~0u && (c3hm & DM_BTN_A) && dm_c3_jcswipe_on && dm_c3_jcswipe_on()) hm |= DM_BTN_B; }   // (c3reload1) the clip nearly empty: the reload key blinks
        { int dm_c3_det_step(void) __attribute__((weak)); if (c->kind == OV_BUTTON && c->btn == DM_BTN_ZR && c3cm == ~0u && dm_c3_det_step && dm_c3_det_step() == 1) hm |= DM_BTN_ZR; }   // (c3styles3) and the fire key, when the theme draws it   // (c3det1) the detonator in hand: the aim button blinks (it fires the charges)
        if (hub_on && c->kind == OV_BUTTON && (c->btn == DM_BTN_PLUS || (c3cm == ~0u && c->btn == DM_BTN_MINUS))) hm = 0;   // (patch-c3hub1/hub2) asked: the gear pulses (+ in every pad, − on the game's)
        if (c->kind == OV_DPAD && hm && c3cm == ~0u && ov_off(c)) { int ar = 0; for (int j = 0; j < OV_N; j++) if (ov_c3_arrow(&L[j]) && !ov_off(&L[j])) ar = 1; if (ar) hm = 0; }   // hidden d-pad, arrows shown: they blink
        { static int hb = -1; if (hb < 0) { const char *e = getenv("DM_C3_HIDDEN_BLINK"); hb = e && atoi(e) != 0; }   // (c3hidden1) a hidden key does not blink when the game asks for it; DM_C3_HIDDEN_BLINK=1: as before
          if (!hb && ov_off(c) && c->kind != OV_MENU && !(c->kind == OV_BUTTON && (c->btn == DM_BTN_LS || (c->btn == DM_BTN_L && dm_c3_sw && !dm_c3_sw(C3SW_ARMOUR))))) hm = 0; }   // (c3hidden1) except the armour key (L) while the automatic armour is off: a level that asks for it still blinks it
        if (c->kind == OV_MENU || (ov_off(c) && !hm && !(c->kind == OV_BUTTON && c->btn == DM_BTN_LS && dm_overlay_pressed(i, 0) && !run_ring))) continue;
        if (!hm && !ov_c3_ctx_shows(c, c3cm)) continue;   // (patch-c3ctx1) not on this context's pad (unless the game asks for it)
        ov_box(c, W, H, b); float kc = k * ov_cscale(c) * (hm && c->kind != OV_DPAD && !(dm_is_c3() && soft && c3cm == ~0u && c->kind == OV_BUTTON) ? (soft ? 1.f + 0.12f * pz : 1.15f) : 1.f);   /* (c3fermo1) the user: the red beat and the key grew too: on the game's pad the red alone */   /* (patch-c3hint4: the d-pad stays its size, only the asked direction lights) */ int stick = c->kind == OV_STICK_L || c->kind == OV_STICK_R, held = c->kind != OV_DPAD && (dm_overlay_pressed(i, 0) != 0 || hm);
        float alpha_c = hm && c->kind != OV_DPAD ? 1.f : alpha;
        if (c->kind == OV_BUTTON && c3cm != ~0u && dm_c3_wm_group) {   // (patch-c3wm1) the group's hexagon, a little bigger while pressed
            int g = dm_c3_wm_group((uint32_t)c->btn);
            if (g < 0) continue;
            if (g > 0 && g <= 6 && c3g[g]) { ov_tsp(cb, t, c3g[g], b[0], b[1], k * ov_cscale(c) * (dm_overlay_pressed(i, 0) ? 1.1f : 1.f), alpha); continue; }
        }
        float kx = 0, ky = 0; if (stick) { dm_overlay_knob(c->kind == OV_STICK_R, &kx, &ky); kx *= t->travel * kc; ky *= t->travel * kc; dm_overlay_stick_at(c->kind == OV_STICK_R, W, H, b); }   // (Stick area half screen: base and knob where the finger went down)
        int cap = -1;   // (patch-c3en2) the control's first rest layer: the key cap
        int en_r = c->kind == OV_BUTTON && c->btn == DM_BTN_R && c3cm == ~0u && dm_c3_energy ? dm_c3_energy() : -1;   // (patch-c3en3) the cloak's button: the suit's energy
        if (en_r >= 0 && en_r < DM_C3_EN_LOW) {   // nearly empty: the whole button blinks (key cap and icon), 0.6 s a beat, never fully gone
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9;
            alpha_c *= 0.2f + 0.8f * (0.5f + 0.5f * cosf((float)(fmod(tt, 0.6) / 0.6 * 6.283185307)));
        }
        if (c->kind == OV_BUTTON && ((c->btn == DM_C3_BTN_WEAPONMENU && c3cm != ~0u && (c3cm & DM_C3_BTN_WEAPONMENU))   // (patch-c3wmback1) in the weapon menu: the back arrow
                                     || (c->btn == DM_BTN_MINUS && c3cm != ~0u && (c3cm & DM_BTN_MINUS) && !(c3cm & DM_C3_BTN_WEAPONMENU)))) {   // (patch-c3pause2) − in a menu with a legend (the suit's: − CHIUDI) too
            if (c->btn == DM_BTN_MINUS && ov_c3_symkey(cb, t, c, b[0], b[1], kc * 0.94f, dm_overlay_pressed(i, 0) != 0, 0.f, alpha_c)) continue;   // (c3tuta1) the suit's menu: as the other keys, as big as it was
            const ov_tsprite *bi = NULL, *bh = NULL; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 16) { if (t->sp[j].state == OVT_IDLE) bi = &t->sp[j]; else if (t->sp[j].state == OVT_HELD) bh = &t->sp[j]; }
            if (bi) { ov_tsp(cb, t, c->btn == DM_BTN_MINUS && dm_overlay_pressed(i, 0) && bh ? bh : bi, b[0], b[1], kc, alpha_c); continue; }   // (c3indietro1) the weapon menu's: at rest. The patch holds - as long as that menu is open, so "pressed" was always true there and the arrow stayed lit
        }
        if (c->kind == OV_BUTTON && c->btn == DM_BTN_Y && c3cm == ~0u && 0 && dm_c3_y_skip && dm_c3_y_skip()) {   /* nx2arm-c3: no skip look on the game's pad */   // (patch-c3load3) an in-engine film on the game's pad: Y is skip
            const ov_tsprite *fp = NULL, *fh = NULL;
            for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 14) { if (t->sp[j].state == OVT_PLAIN) fp = &t->sp[j]; else if (t->sp[j].state == OVT_PLAINH) fh = &t->sp[j]; }
            if (fp) {
                int pon = dm_overlay_pressed(i, 0) != 0;
                if (soft && hm && !pon) { ov_tsp(cb, t, fp, b[0], b[1], kc, alpha); if (fh) ov_tsp(cb, t, fh, b[0], b[1], kc, pz); continue; }
                ov_tsp(cb, t, held && fh ? fh : fp, b[0], b[1], kc, alpha_c); continue;
            }
        }
        if (c->kind == OV_BUTTON && c->btn == DM_BTN_Y && dm_c3_film_kind && c3cm != ~0u) {   // (patch-c3load1, revisione 2c) Y on the films' pad: the triangle (loading) or skip (film)
            int fk = dm_c3_film_kind(); const ov_tsprite *fp = NULL, *fh = NULL;
            if (0) for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 12 + fk)   /* nx2arm-c3: only the films' skip; loading screens and the death screen keep the plain Y */ { if (t->sp[j].state == OVT_PLAIN) fp = &t->sp[j]; else if (t->sp[j].state == OVT_PLAINH) fh = &t->sp[j]; }
            if (fp) {
                int pon = dm_overlay_pressed(i, 0) != 0;
                if (fk == 1 && !pon) { ov_tsp(cb, t, fp, b[0], b[1], k * ov_cscale(c), alpha); continue; }   // (2f) a loading screen: steady, no blink (the game asks at its start, not at its end)
                if (soft && hm && !pon) { ov_tsp(cb, t, fp, b[0], b[1], kc, alpha); if (fh) ov_tsp(cb, t, fh, b[0], b[1], kc, pz); continue; }
                ov_tsp(cb, t, held && fh ? fh : fp, b[0], b[1], kc, alpha_c); continue;
            }
        }
        if (ov_c3_own(c)) continue;   // (c3giro1) drawn under, by ov_c3_own_under
        if (dm_is_c3() && c3cm == ~0u && !g_c3_drawedit && c->kind == OV_BUTTON && c->btn == DM_BTN_UP && ov_c3_nano() && ov_c3_mapvisor(cb, t, dm_overlay_pressed(i, 0) != 0, hm && !dm_overlay_pressed(i, 0) ? (soft ? pz : 1.f) : 0.f)) continue;   // on the high minimap: a piece of it
        if (ov_c3_symkey(cb, t, c, b[0], b[1], kc, dm_overlay_pressed(i, 0) != 0, hm ? (soft ? pz : 1.f) : 0.f, alpha_c)) continue;
        if (ov_c3_wmhex_key(c)) {   // nx2arm-c3 (c3wmhex2): the weapon customisation menu's A/B/X/Y: the hexagon and its letter are drawn under (overlay pass); nothing of the theme's here
            continue;   // (c3wmhex3) the letter is drawn with the hexagon
        }
        if (ov_c3_aimbare(t, c) && c3cm == ~0u) {   // (c3mira1) the aim key: its sight alone, larger, in the middle of the key (Colour's lies 7 pixels to the right in its cell); asked for: the red key beats under it
            int pr = dm_overlay_pressed(i, 0) != 0; float kq = k * ov_cscale(c), hs = 62.f;
            ov_tsprite m = {i, -1, OVT_IDLE, (ov_c3_nano() ? 484.f : 491.5f) - hs, 290.5f - hs, 2 * hs, 2 * hs, 0, 0}; m.ox = m.oy = -hs / t->scale;
            if (hm && !pr) ov_c3_redcap(cb, t, b[0], b[1], 184.f / t->scale * kq, soft ? pz : 1.f);
            if (!ov_off(c) || hm) ov_tsp(cb, t, &m, b[0], b[1], kq * (pr ? 1.32f : 1.20f), pr || hm ? 1.f : fminf(1.f, alpha * 1.1f));
            continue;
        }
        if (dm_is_c3() && c3cm == ~0u && !g_c3_drawedit && c->kind == OV_BUTTON && c->btn == DM_BTN_Y && !dm_c3_car_pad() && ov_c3_scenekey(cb, t, b[0], b[1], kc, dm_overlay_pressed(i, 0) != 0, hm ? (soft ? pz : 1.f) : 0.f, alpha)) continue;
        if (dm_is_c3() && c3cm == ~0u && !g_c3_drawedit && c->kind == OV_BUTTON && (c->btn == DM_BTN_Y || c->btn == DM_BTN_RS) && ov_c3_gunkey(cb, t, c->btn == DM_BTN_RS, b[0], b[1], kc, dm_overlay_pressed(i, 0) != 0, hm != 0, soft ? pz : 1.f, alpha)) continue;
        int xp = ov_c3_isexpl(c), xf[8] = {0};   // (c3giro4) the explosives key: the first layer of each look only (the key cap), the icon queued
        if (xp) { for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { ov_c3_expl_q(b[0], b[1], t->sp[j].w / t->scale * kc, alpha_c); break; } }
        if (dm_is_c3() && soft && hm && c3cm == ~0u && c->kind == OV_BUTTON && !dm_overlay_pressed(i, 0) && ov_c3_redask(cb, t, i, xp, b[0], b[1], kc, pz, ov_off(c) ? 0.f : alpha)) continue;   // (c3rosso2) the game's pad only: the menus', the films' Y as before
        for (int j = 0; j < t->n; j++) {
            const ov_tsprite *s = &t->sp[j]; if (s->ctl != i || s->state == OVT_DECOR) continue;
            if (xp && s->state >= 0 && s->state < 8) { if (xf[s->state]++) continue; }
            if (cap < 0 && s->state == OVT_IDLE) cap = j;
            if (s->state == OVT_KNOB) { ov_tsp(cb, t, s, b[0] + kx, b[1] + ky, kc, alpha_c); continue; }
            int pon = c->kind == OV_DPAD ? s->dir >= 0 && dm_overlay_pressed(i, OV_DPAD_BITS[s->dir]) != 0 : dm_overlay_pressed(i, 0) != 0;
            int ask = c->kind == OV_DPAD ? s->dir >= 0 && (c3hm & OV_DPAD_BITS[s->dir]) != 0 : hm != 0;
            int on = c->kind == OV_DPAD ? pon || ask : held;
            int want = on ? (c3plain[i] ? OVT_PLAINH : OVT_HELD) : (c3plain[i] ? OVT_PLAIN : OVT_IDLE);
            if (run_ring && c->kind == OV_STICK_L) want = OVT_RUN;   // (patch-c3skin3) the ring in the L3 blue while running
            if (soft && ask && !pon && !(run_ring && c->kind == OV_STICK_L)) {   // (patch-c3pop4) asked: its rest look under (not for a hidden control), the pressed look over it fading in and out
                if (s->state == (c3plain[i] ? OVT_PLAIN : OVT_IDLE) && !ov_off(c)) ov_tsp(cb, t, s, b[0], b[1], kc, alpha);
                if (s->state == (c3plain[i] ? OVT_PLAINH : OVT_HELD)) ov_tsp(cb, t, s, b[0], b[1], kc, pz);
                continue;
            }
            if (s->state == want && want == OVT_IDLE && j != cap && c->kind == OV_BUTTON && c->btn == DM_BTN_R && c3cm == ~0u && dm_c3_energy) {   // (patch-c3en2)
                int en = en_r;   // the cloak's icon is the suit's energy: lit from the bottom up to it, the rest faint
                if (en >= 0) {
                    float f = en > 100 ? 1.f : en / 100.f, a = alpha_c; ov_tsp(cb, t, s, b[0], b[1], kc, a * 0.25f);
                    if (f > 0) { ov_tsprite fs = *s; float cut = s->h * (1 - f); fs.v += cut; fs.h -= cut; fs.oy += cut / t->scale; ov_tsp(cb, t, &fs, b[0], b[1], kc, a); }
                    continue;
                }
            }
            if (s->state == want) ov_tsp(cb, t, s, b[0], b[1], kc, alpha_c);
        }
    }
}
static void ov_theme_menu(VkCommandBuffer cb, const ov_theme *t, int i, float alpha) {
    const ov_ctl *c = &OV_LAYOUTS[t->layout][i]; float W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(c, W, H, b);
    int held = dm_overlay_pressed(i, 0) != 0;
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == (held ? OVT_HELD : OVT_IDLE)) ov_tsp(cb, t, &t->sp[j], b[0], b[1], ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), alpha);
}
static void ov_c3_rrect(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float cr, float a);   // (c3jcs11) below
static int g_wicon_sp = SP_MINT;   // (c3hudfreccia3) the bow icon's colour (the arrow kind's beside the count)
static float g_halo;   // (c3bordo1) > 0: what is drawn with blocks and lines comes out black, this much wider on each side: a first pass under the thin things of the HUD, so they stay readable on a bright scene
static void ov_block(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha) {   // a solid rectangle in a block sprite's colour
    if (g_halo > 0) { sp = SP_BLACK; x0 -= g_halo; y0 -= g_halo; x1 += g_halo; y1 += g_halo; alpha *= 0.42f; }
    float bx = g_ov.sp[sp][0], by = g_ov.sp[sp][1]; ov_rect(cb, x0, y0, x1, y1, bx - 2, by - 2, bx + 2, by + 2, alpha);
}
// nx2arm-c3 (c3mapa1, DM_C3_MAP=0 turns it off): the game's minimap (bottom left of its HUD, under the thumb) is also drawn as a round window in the top left corner: strips of the
// game's own picture, each as wide as the circle's chord there. The original is darkened. All places are fractions of the window (x of its width, y and radii of its height):
// DM_C3_MAP_SRC=cx,cy,r (the circle cut out), DM_C3_MAP_DST=cx,cy,r (where it goes), DM_C3_MAP_COVER=x0,y0,x1,y1 (the original's rectangle, darkened)
static float g_c3map_src[3] = {0.1679f, 0.8593f, 0.0907f}, g_c3map_dst[3] = {0.0500f, 0.1200f, 0.0926f}, g_c3map_cov[4] = {0.1070f, 0.7650f, 0.2100f, 0.9550f};
static int c3map_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DM_C3_MAP"); on = !(e && !atoi(e));
        const char *v;
        if ((v = getenv("DM_C3_MAP_SRC"))) sscanf(v, "%f,%f,%f", &g_c3map_src[0], &g_c3map_src[1], &g_c3map_src[2]);
        if ((v = getenv("DM_C3_MAP_DST"))) sscanf(v, "%f,%f,%f", &g_c3map_dst[0], &g_c3map_dst[1], &g_c3map_dst[2]);
        if ((v = getenv("DM_C3_MAP_COVER"))) sscanf(v, "%f,%f,%f,%f", &g_c3map_cov[0], &g_c3map_cov[1], &g_c3map_cov[2], &g_c3map_cov[3]);
    }
    return on;
}
static void ov_c3_map_cover(VkCommandBuffer cb) {   // the original minimap's rectangle darkened (the circle shows it at the top)
    if (!c3map_on() || dm_c3_ctx_mask() != ~0u) return;
    float W = (float)g_sext.width, H = (float)g_sext.height;
    ov_block(cb, SP_BLACK, g_c3map_cov[0] * W, g_c3map_cov[1] * H, g_c3map_cov[2] * W, g_c3map_cov[3] * H, 0.92f);
}
static void ov_frame(VkCommandBuffer cb, int sp, const float b[4], float t, float alpha) {   // a rectangle's outline around a control's box (b: ov_box), t pixels thick
    float x0 = b[0] - b[2] - t, x1 = b[0] + b[2] + t, y0 = b[1] - b[3] - t, y1 = b[1] + b[3] + t;
    ov_block(cb, sp, x0, y0, x1, y0 + t, alpha); ov_block(cb, sp, x0, y1 - t, x1, y1, alpha); ov_block(cb, sp, x0, y0 + t, x0 + t, y1 - t, alpha); ov_block(cb, sp, x1 - t, y0 + t, x1, y1 - t, alpha);
}
static int ov_c3_blink(int which, int shown) {   // (patch-c3use7) blink phase counted from the pop-up's appearance, lit first; AFFERRA (which 1, short-lived) steady
    static int was[2]; static int64_t t0[2]; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (shown && !was[which]) t0[which] = ms;
    was[which] = shown != 0; return which == 1 || (ms - t0[which]) % 600 < 350;
}
static float ov_c3_pulse(int which, int shown) {   // (patch-c3pop4) soft: 1 at the appearance, down to 0.4 and back every 1.2 s; AFFERRA (which 1) steady
    static int was[2]; static int64_t t0[2]; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (shown && !was[which]) t0[which] = ms;
    was[which] = shown != 0; if (which == 1) return 1.f;
    return 0.4f + 0.6f * (0.5f + 0.5f * cosf((float)((ms - t0[which]) % 1200) / 1200.f * 6.2831853f));
}
static void ov_c3_use_draw1(VkCommandBuffer cb, const ov_ctl *L, int which);
static void ov_c3_use_draw(VkCommandBuffer cb, const ov_ctl *L) { ov_c3_use_draw1(cb, L, 0); }
static void ov_c3_use_draw1(VkCommandBuffer cb, const ov_ctl *L, int which) {   // (patch-c3use1; the procedural texture bound; which 1: AFFERRA, patch-c3use6)
    int dm_c3_use_state(void), dm_c3_grab_state(void); int us = which ? (dm_c3_grab_state() ? 3 : 0) : dm_c3_use_state(); float u[3];
    if (!us || !ov_c3_pop_box(L, (float)g_sext.width, (float)g_sext.height, which, u)) return;
    if (!ov_c3_blink(which, us)) return;   // (patch-c3use4: blinks; c3use7: from its appearance)
    ov_sprite(cb, SP_GDISC, u[0], u[1], u[2], 0.92f);
    const char *s = us == 3 ? "AFFERRA" : us == 2 ? "PRENDI" : "USA"; float w1 = ov_fps_len(s, 1), k = fminf(u[2] * 0.62f / (float)g_ov.gl, w1 > 0 ? u[2] * 1.55f / w1 : 1);
    ov_fps_text(cb, 2, s, u[0] - ov_fps_len(s, k) / 2, u[1] - (float)g_ov.gl * k / 2, k);
}
// nx2arm-c3: the USE button's circle and key styles, drawn with the procedural texture bound (before the theme's pass, which then puts the action's picture on the
// filled circle): an empty white circle that fills and beats with something to use; a plain dark key with USE on it that blinks red
// nx2arm-c3: with the gear's row off (DM_C3_HUB=0) +, - and the gear are buttons of their own again: a round key under each, as the row had
static void ov_c3_caps_under(VkCommandBuffer cb, const ov_ctl *L) {
    if (ov_c3_hub_on()) return;
    uint32_t mask = dm_c3_ctx_mask(); float W = (float)g_sext.width, H = (float)g_sext.height;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; int menu = c->kind == OV_MENU, pm = c->kind == OV_BUTTON && (c->btn == DM_BTN_PLUS || c->btn == DM_BTN_MINUS);
        if (!(menu || pm) || ov_off(c) || dm_overlay_hidden(dm_overlay_layout(), i)) continue;
        if (menu && dm_c3_tab_on && dm_c3_tab_on()) continue;   // (c3tab1)
        if (pm && !(mask & c->btn)) continue;
        if (c->btn == DM_BTN_MINUS && pm && mask != ~0u) continue;   // (on the menus' pads - is their own square back key: no round key under it)
        float b[4]; ov_box(c, W, H, b); float r = fmaxf(b[2], b[3]) * 1.18f; if (menu && r > H * 0.062f) r = H * 0.062f;   // (the gear's box is a large touch area: its key stays icon-sized)
        ov_sprite(cb, SP_KEY, b[0], b[1], r, 0.85f);
    }
}
static void ov_c3_fillpoly(VkCommandBuffer cb, int sp, const float *p, int n, float a);
int dm_c3_wm_part(uint32_t btn) __attribute__((weak));   // loader.c
// (c3parti1) the user: in the weapon menu one pressed at random: the letters stand on the weapon, the keys at the thumb, and nothing told what a key changes. The key as the others of the look (two corners cut), in its
// letter's colour, with the part's picture and name; the letter small on its corner, as on the weapon
// (c3esagoni1) the user: the pictures in the hexagons beside the weapon in place of the letters, and our keys hexagons too: the same ready picture on both sides (devtools/c3_part_hexagons.py), no letter, no name.
// 0: a sheet or a look without them, the key is drawn as before. C3P_HEX: the hexagon's half width in the key's (front_android.c c3_hit_shape has the same)
#define C3P_HEX 1.38f
static int ov_c3_parthex(VkCommandBuffer cb, float x, float y, float R, int pressed, float a, int part) {
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; if (!t || t->layout != 1 || t->w != 2048 || t->h < 3548 || part < 1 || part > 6 || !dm_c3_icostyle || dm_c3_icostyle() != 1) return 0;
    ov_tsprite m = {0, -1, OVT_IDLE, 4.f + 202.f * (float)(part - 1), 3346, 200, 200, 0, 0}; m.ox = m.oy = -100.f / t->scale; float r = R * C3P_HEX * (pressed ? 1.06f : 1.f);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, r / 96.f * t->scale, pressed ? 1.f : 0.5f + 0.5f * a);
    if (pressed) { ov_tsprite v = {0, -1, OVT_IDLE, 1220, 2884, 150, 150, 0, 0}; v.ox = v.oy = -75.f / t->scale; ov_tsp(cb, t, &v, x, y, r / 70.f * t->scale, 1.f); }
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); return 1;
}
static void ov_c3_partkey(VkCommandBuffer cb, float x, float y, float R, int col, int pressed, float a, char L, int part) {
    if (ov_c3_parthex(cb, x, y, R, pressed, a, part)) return;
    float hw = R * 1.45f, hh = R * 0.90f, q = hh * 0.36f, P[12] = {x - hw, y - hh, x + hw - q, y - hh, x + hw, y - hh + q, x + hw, y + hh, x - hw + q, y + hh, x - hw, y + hh - q};
    float e = fmaxf(2.f, R * 0.045f) * (pressed ? 1.8f : 1.f), w = fmaxf(2.f, R * 0.085f), s = R * 0.50f, py = y - hh * 0.24f, *n = g_ov.sp[SP_PART1 + part - 1], wa = fminf(1.f, a * 1.4f), k = fminf(1.f, hw * 1.8f / (2 * n[2]));
    ov_c3_fillpoly(cb, SP_BLACK, P, 6, 0.62f * a); ov_c3_fillpoly(cb, col, P, 6, (pressed ? 0.55f : 0.26f) * a);
    for (int i = 0; i < 6; i++) { int m = (i + 1) % 6; ov_c3_line(cb, col, P[2 * i], P[2 * i + 1], P[2 * m], P[2 * m + 1], e, pressed ? 1.f : a); }
    #define PL(x0, y0, x1, y1, lw) ov_c3_line(cb, SP_WHITE, x + (x0) * s, py + (y0) * s, x + (x1) * s, py + (y1) * s, lw, wa)
    if (part == 1) { ov_sprite(cb, SP_RING, x, py, s * 0.72f, wa); PL(-1.f, 0, -0.35f, 0, w); PL(0.35f, 0, 1.f, 0, w); PL(0, -1.f, 0, -0.35f, w); PL(0, 0.35f, 0, 1.f, w); }   // a sight
    else if (part == 2) { PL(-1.5f, 0, 0.5f, 0, w * 1.6f); PL(0.6f, 0, 1.4f, 0, w * 3.4f); }                                                  // a barrel and what is on its end
    else if (part == 3) { PL(-1.5f, -0.5f, 1.5f, -0.5f, w * 1.4f); PL(-0.8f, 0.35f, 0.9f, 0.35f, w * 3.4f); }                                // under the barrel
    else if (part == 4) { for (int i = -1; i <= 1; i++) { PL(i * 0.6f, -0.35f, i * 0.6f, 0.7f, w * 2.2f); PL(i * 0.6f, -0.75f, i * 0.6f, -0.5f, w * 1.2f); } }   // rounds
    else if (part == 5) { PL(-1.4f, 0, 1.2f, 0, w); PL(0.75f, -0.42f, 1.3f, 0, w); PL(0.75f, 0.42f, 1.3f, 0, w); PL(-1.4f, 0, -1.65f, -0.35f, w); PL(-1.4f, 0, -1.65f, 0.35f, w); PL(-1.1f, 0, -1.35f, -0.35f, w); PL(-1.1f, 0, -1.35f, 0.35f, w); }   // an arrow
    else for (int i = -1; i <= 1; i++) { PL(i * 0.7f - 0.3f, -0.6f, i * 0.7f + 0.3f, 0, w * 1.3f); PL(i * 0.7f - 0.3f, 0.6f, i * 0.7f + 0.3f, 0, w * 1.3f); }   // how hard the bow is drawn, as the game's own
    #undef PL
    ov_sprite_wh(cb, SP_PART1 + part - 1, x, y + hh * 0.62f, n[2] * k, n[3] * k, wa);
    ov_c3_hexkey(cb, x - hw + R * 0.06f, y - hh + R * 0.06f, R * 0.40f, col, 0, 1.f, L);
}
static void ov_c3_wmhex_under(VkCommandBuffer cb, const ov_theme *t) {   // (c3wmhex2) the hexagons under the weapon menu's A/B/X/Y (the procedural texture bound here)
    if (!t) return; const ov_ctl *L = OV_LAYOUTS[t->layout]; uint32_t mask = dm_c3_ctx_mask(); float W = (float)g_sext.width, H = (float)g_sext.height;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (!ov_c3_wmhex_key(c) || ov_off(c) || dm_overlay_hidden(dm_overlay_layout(), i) || !(mask & c->btn)) continue;
        float b[4]; ov_box(c, W, H, b); float kc = ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), R = 0;
        for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { R = t->sp[j].w / t->scale * kc / 2; break; }
        if (R <= 0) R = fmaxf(b[2], b[3]);
        int bt = (int)c->btn, col = bt == DM_BTN_A ? SP_RED : bt == DM_BTN_B ? SP_VIOLET : bt == DM_BTN_X ? SP_BLUE : SP_GREEN;
        int part = dm_c3_wm_part ? dm_c3_wm_part((uint32_t)bt) : 0; if (part) { ov_c3_partkey(cb, b[0], b[1], R, col, dm_overlay_pressed(i, 0) != 0, dm_overlay_opacity(), bt == DM_BTN_A ? 'A' : bt == DM_BTN_B ? 'B' : bt == DM_BTN_X ? 'X' : 'Y', part); continue; }
        ov_c3_hexkey(cb, b[0], b[1], R * 1.05f, col, dm_overlay_pressed(i, 0) != 0, dm_overlay_opacity(), bt == DM_BTN_A ? 'A' : bt == DM_BTN_B ? 'B' : bt == DM_BTN_X ? 'X' : 'Y');
    }
}

static void ov_c3_letters(VkCommandBuffer cb, const ov_theme *t) {   // (c3letters1) a small hexagon with the Y in the corner of the Y key on the game's pad; DM_C3_LETTERS=0 hides them
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_LETTERS"); on = e && atoi(e) > 0; }   // (c3avanti4) off: the game's message shows the go on sign, not Y
    if (!on || !t) return; uint32_t mask = dm_c3_ctx_mask(); if (mask != ~0u && !(dm_c3_film_kind && dm_c3_film_kind())) return;   // the game's pad, and (c3avanti3) a film's, a loading screen's or a death's: the game writes "press Y" there and the key had the go on sign alone; not the menus'
    if (mask == ~0u) {   // (c3y1) the user: in play the letter is of no use any more: there in a scene, or while the game asks for Y
        uint32_t dm_c3_hint_mask(void); int dm_c3_scene(void) __attribute__((weak)); if (!(dm_c3_scene && dm_c3_scene()) && !(dm_c3_y_skip && dm_c3_y_skip()) && !(dm_c3_hint_mask() & DM_BTN_Y)) return; }
    const ov_ctl *L = OV_LAYOUTS[t->layout]; float W = (float)g_sext.width, H = (float)g_sext.height;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; int bt = (int)c->btn;
        if (c->kind != OV_BUTTON || ov_off(c) || dm_overlay_hidden(dm_overlay_layout(), i) || (dm_overlay_gone && dm_overlay_gone(t->layout, i)) || bt != DM_BTN_Y) continue;   // only the Y key: it is the one the films ask for, with no hint of its own
        float b[4]; ov_box(c, W, H, b); float kc = ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), R = 0;
        for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { R = t->sp[j].w / t->scale * kc / 2; break; }
        if (R <= 0) R = fmaxf(b[2], b[3]);
        float rb = R * 0.42f;   // the badge: a little under half the key
        ov_c3_hexkey(cb, b[0] - R * 0.72f, b[1] - R * 0.72f, rb, SP_MINT, 0, g_scn_a >= 0 ? g_scn_a : dm_overlay_opacity(), bt == DM_BTN_A ? 'A' : bt == DM_BTN_B ? 'B' : bt == DM_BTN_X ? 'X' : 'Y');
    }
}

// nx2arm-c3 (c3giro1): three keys of the game's pad drawn here (the procedural texture bound), not with the theme's sprites: the cloak (R) as a small white circle
// (its touch area as before), the jump (B, with the swipe) as a dot with arrows up and down, the fire (ZR) as a circle coloured by the loaded arrow (a bullet for a gun).
// DM_C3_CLOAK_DOT=0, DM_C3_JUMP_ARROWS=0, DM_C3_FIRE_ICON=0: the theme's own as before; DM_C3_CLOAK_DOT_K: the circle's size (default 0.4 of the key)
uint32_t dm_c3_hint_mask(void) __attribute__((weak));
int dm_c3_jcswipe_on(void) __attribute__((weak)), dm_c3_jcts(void) __attribute__((weak)), dm_c3_r3left(float, float, float *) __attribute__((weak)); void dm_c3_ammo_name(char *, int) __attribute__((weak));
static int ov_c3_envon(const char *n, int *v) { if (*v < 0) { const char *e = getenv(n); *v = !(e && !strcmp(e, "0")); } return *v; }
int dm_is_c3(void);   // c3_game.c: Crysis 3's runtime
static int ov_c3_own(const ov_ctl *c) {   // 1: this key is drawn by ov_c3_own_under, not by the theme
    if (!dm_is_c3() || c->kind != OV_BUTTON || dm_c3_ctx_mask() != ~0u || dm_c3_car_pad()) return 0;   // (c3aree2: in the editor too: the keys as they are in play)
    static int cd = -1, ja = -1, fi = -1;
    if (c->btn == DM_BTN_R) { (void)cd; return dm_c3_cloakst ? dm_c3_cloakst() != 2 : ov_c3_envon("DM_C3_CLOAK_DOT", &cd); }   // (c3menu2: the menu's Cloak key row; Classic: the theme's)
    if (c->btn == DM_BTN_B) return ov_c3_envon("DM_C3_JUMP_ARROWS", &ja) && dm_c3_jcswipe_on && dm_c3_jcswipe_on();
    if (c->btn == DM_BTN_ZR) return ov_c3_envon("DM_C3_FIRE_ICON", &fi);
    return 0;
}
static int ov_c3_nano(void) { return dm_c3_icostyle && dm_c3_icostyle() == 1; }   // (c3nano1) the Nanosuit look: white pictures on green keys with two corners cut (phone_verde.png); the keys drawn here follow it
static int g_ownsh;   // the shade alone (a sheet that has it): no red line round the keys drawn by ov_c3_own_under
static float g_ownred;   // (c3rosso2) > 0: the key being drawn by ov_c3_own_under is asked for: how much red its ground has now
static void ov_c3_fillpoly(VkCommandBuffer cb, int sp, const float *p, int n, float a);
static void ov_c3_keycap(VkCommandBuffer cb, float x, float y, float hw, float hh, int pressed, float a, float op) {   // (c3nano1) hw, hh: half its width and height
    if (g_ownred > 0 && !g_ownsh) { float q = fminf(hw, hh) * 0.36f, P[12] = {x - hw, y - hh, x + hw - q, y - hh, x + hw, y - hh + q, x + hw, y + hh, x - hw + q, y + hh, x - hw, y + hh - q};
        for (int k = 0; k < 6; k++) { int m = (k + 1) % 6; ov_c3_line(cb, SP_RED, P[2 * k], P[2 * k + 1], P[2 * m], P[2 * m + 1], fmaxf(3.f, hw * 0.06f), g_ownred); }
        ov_sprite_wh(cb, SP_KEYF, x, y, hw / 0.88f, hh / 0.88f, 0.51f * op); return; }
    float sx = hw / 0.88f, sy = hh / 0.88f;
    ov_sprite_wh(cb, SP_KEYF, x, y, sx, sy, fminf(1.f, (pressed ? 0.75f : 0.51f) * op)); ov_sprite_wh(cb, SP_KEYR, x, y, sx, sy, pressed ? a : a * (0.58f + 0.42f * fminf(1.f, fmaxf(0.f, (a - op) / fmaxf(0.05f, 1.f - op)))));   // (c3bordispenti1) the rim at rest fainter, as phone_verde.png's; full while pressed or asked for
    if (pressed) ov_sprite_wh(cb, SP_KEYG, x, y, hw / 0.74f, hh / 0.74f, 1.f);
}
static float ov_c3_keyR(const ov_theme *t, int i, const ov_ctl *c, float W, float H, const float b[4]) {   // the key cap's half width on screen
    float kc = ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), R = 0;
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { R = t->sp[j].w / t->scale * kc / 2; break; }
    return R > 0 ? R : fmaxf(b[2], b[3]);
}
static void ov_c3_poly(VkCommandBuffer cb, int sp, float x, float y, float R, const float *p, int n, float lw, float a) {   // a polyline of n points (in key radii)
    for (int k = 1; k < n; k++) ov_c3_line(cb, sp, x + p[2 * k - 2] * R, y + p[2 * k - 1] * R, x + p[2 * k] * R, y + p[2 * k + 1] * R, lw, a);
}
static int ov_c3_ammo_col(const char *nm);   // (below)
static void ov_c3_fillpoly(VkCommandBuffer cb, int sp, const float *p, int n, float a) {   // (c3giro7) a filled polygon (screen points), in thin rows of blocks
    float y0 = 1e9f, y1 = -1e9f; for (int k = 0; k < n; k++) { y0 = fminf(y0, p[2 * k + 1]); y1 = fmaxf(y1, p[2 * k + 1]); }
    float h = fmaxf(1.f, ceilf((y1 - y0) / 80.f)); y0 = floorf(y0);   // (c3frecce1) whole pixels, side by side: the rows overlapped, and a see-through shape was striped
    for (float y = y0; y < y1; y += h) {
        float yc = y + h / 2, xs[16]; int m = 0;
        for (int k = 0; k < n && m < 16; k++) { float ax = p[2 * k], ay = p[2 * k + 1], bx = p[2 * ((k + 1) % n)], by = p[2 * ((k + 1) % n) + 1];
            if ((ay <= yc && by > yc) || (by <= yc && ay > yc)) xs[m++] = ax + (yc - ay) / (by - ay) * (bx - ax); }
        for (int u = 1; u < m; u++) for (int v = u; v > 0 && xs[v - 1] > xs[v]; v--) { float t = xs[v]; xs[v] = xs[v - 1]; xs[v - 1] = t; }
        for (int u = 0; u + 1 < m; u += 2) ov_block(cb, sp, xs[u], y, xs[u + 1], y + h, a);
    }
}
static void ov_c3_arrowhead(VkCommandBuffer cb, int sp, float x, float y, float R, float a) {   // (c3giro7) the weapon menu's arrow: a head pointing up left, two fainter copies trailing
    static const float hp[22] = {0, -26, 6, -19, 10, -8, 10, 8, 4, 4, 2, 14, -2, 14, -4, 4, -10, 8, -10, -8, -6, -19};
    static const float off[3][3] = {{-9, 20, 0.3f}, {9, 10, 0.45f}, {0, 0, 1.f}};
    float sc = R * 0.88f / 38.f, cs = 0.70710678f, sn = -0.70710678f;   // rotated 45 degrees: the tip up left, as the menu's
    for (int c = 0; c < 3; c++) { float q[22];
        for (int k = 0; k < 11; k++) { float lx = hp[2 * k] + off[c][0], ly = hp[2 * k + 1] + off[c][1]; q[2 * k] = x + (lx * cs - ly * sn) * sc; q[2 * k + 1] = y + (lx * sn + ly * cs) * sc; }
        ov_c3_fillpoly(cb, sp, q, 11, a * off[c][2]); }
}
// (c3frecce1) the user: the fire key shows the kind of arrow in the bow as the weapon menu does, in its colour: the impact arrow's heads, a bolt (electric), a burst (explosive), flying
// splinters (airburst). Drawn here as plain shapes; the counter under the top HUD has the same picture. x, y the middle, R half the size
static void ov_c3_arrowpic(VkCommandBuffer cb, int sp, const char *nm, float x, float y, float R, float a) {
    static const float bolt[12] = {0.38f, -1.f, -0.50f, 0.14f, -0.02f, 0.14f, -0.38f, 1.f, 0.50f, -0.24f, 0.04f, -0.24f};
    static const float burst[38] = {-0.62f, 0.78f, -0.98f, 0.02f, -0.60f, 0.16f, -0.66f, -0.92f, -0.27f, -0.34f, -0.08f, -0.66f, 0.13f, -0.38f, 0.42f, -0.90f, 0.45f, -0.20f, 1.f, -0.56f, 0.66f, 0.08f, 0.98f, 0.30f, 0.62f, 0.42f, 0.78f, 0.78f, 0.38f, 0.54f, 0.28f, 0.76f, 0.04f, 0.40f, -0.16f, 0.72f, -0.32f, 0.46f};
    float q[38]; int el = strstr(nm, "Electric") != NULL, ex = strstr(nm, "Explosive") || strstr(nm, "Thermite");
    if (el || ex) { const float *p = el ? bolt : burst; int n = el ? 6 : 19; float k = R * (el ? 0.72f : 0.70f); for (int i = 0; i < n; i++) { q[2 * i] = x + p[2 * i] * k; q[2 * i + 1] = y + p[2 * i + 1] * k; } ov_c3_fillpoly(cb, sp, q, n, a); return; }
    if (strstr(nm, "AirBurst")) {
        float k = R * 0.76f, ox = x - 0.80f * k, oy = y + 0.80f * k; static const float ry[6][4] = {{98, 6, 1.45f, 0.6f}, {80, 7, 1.78f, 1.f}, {62, 5, 1.90f, 0.6f}, {45, 7, 2.15f, 1.f}, {27, 5, 1.94f, 0.6f}, {9, 7, 1.80f, 1.f}};   // each splinter: its angle, half its width (degrees), its length, how bright; (c3storto1) the user: no ball at their foot
        for (int i = 0; i < 6; i++) { float t0 = (ry[i][0] - ry[i][1]) * 0.01745329f, t1 = (ry[i][0] + ry[i][1]) * 0.01745329f, r0 = 0.50f * k, r1 = ry[i][2] * k;
            float p[8] = {ox + cosf(t0) * r0, oy - sinf(t0) * r0, ox + cosf(t0) * r1, oy - sinf(t0) * r1, ox + cosf(t1) * r1, oy - sinf(t1) * r1, ox + cosf(t1) * r0, oy - sinf(t1) * r0}; ov_c3_fillpoly(cb, sp, p, 4, a * ry[i][3]); }
        return; }
    ov_c3_arrowhead(cb, sp, x, y, R, a);
}
// (c3arcopic1) the user chose the pictures: a bow with the kind's arrow on the fire key, its tip alone beside the counter, grey with no arrows left. Ready pictures in the phone skins'
// sheets (devtools/c3_arrow_icon.py has the same places): one draw each. The procedural texture is bound before and after. d: the picture's side on screen. 0: no such sheet
static int ov_c3_firetex(VkCommandBuffer cb, float x, float y, float d, float a) {   // d: its side on screen; the procedural texture bound before and after
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; if (!t || t->layout != 1 || t->w != 2048 || t->h < 3048) return 0;
    ov_tsprite m = {0, -1, OVT_IDLE, 440, 2860, 168, 168, 0, 0}; m.ox = m.oy = -84.f / t->scale;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, d * t->scale / 168.f, a);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); return 1;
}
static void ov_c3_shade(VkCommandBuffer cb, int k, float x, float y, float hw, float a) {   // the shaded red under a key drawn here: 1 the cloak's key, 2 the fire key's disc, 3 the one jump / crouch key; hw: half its width on screen
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; if (a <= 0 || !ov_c3_shaded(t)) return;
    int col = k == 1 && !ov_c3_nano(); ov_tsprite m = {0, -1, OVT_IDLE, 192 * k, 3064, 184, k == 3 ? 272 : 184, 0, 0}; m.ox = (col ? -91.5f : -92.f) / t->scale; m.oy = (k == 3 ? -136.f : col ? -89.f : -92.f) / t->scale;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, hw * t->scale / (col ? 86.f : 80.f), fminf(1.f, a));
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
}
static int ov_c3_arrowtex(VkCommandBuffer cb, const char *nm, int tip, int none, float x, float y, float d, float a) {
    static const short BOW[2][4][2] = {{{744, 2456}, {912, 2456}, {1080, 2456}, {1248, 2456}}, {{1432, 2280}, {1600, 2280}, {1604, 1808}, {1772, 1808}}}, TIP[2][2] = {{1872, 0}, {972, 1092}};
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; if (!t || t->layout != 1 || t->w != 2048 || t->h < 2640) return 0;
    if (!cb) return 1;
    int k = strstr(nm, "Electric") ? 1 : strstr(nm, "Explosive") || strstr(nm, "Thermite") ? 2 : strstr(nm, "AirBurst") ? 3 : 0; none = !!none; float s = tip ? 84.f : 168.f;
    ov_tsprite m = {0, -1, OVT_IDLE, tip ? TIP[none][0] + 84 * (k & 1) : BOW[none][k][0], tip ? TIP[none][1] + 84 * (k >> 1) : BOW[none][k][1], s, s, 0, 0}; m.ox = m.oy = -s / 2 / t->scale;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, d * t->scale / s, a);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); return 1;
}
// (c3armi1) the user: which weapon is in hand cannot be seen while cloaked, and only one top HUD told it, with poor pictures: a ready picture beside the counter in every one, by the kind of
// weapon. The kind comes from the ammunition's name (the game's own list, AllInOne_HUD_3D_Ammo_*.gfx); a name not known here: no picture rather than a wrong one. -1 none
// 0 pistol 1 smg 2 rifle 3 shotgun 4 sniper 5 heavy 6 rockets 7 launcher 8 charge 9 alien 10 grenade (devtools/c3_weapon_icons.py: the same order and places)
static int ov_c3_wkind(const char *nm, const char *wn) {   // nm the ammunition, wn the weapon
    static const struct { const char *n; signed char k; } T[] = {{"Lightning", 9}, {"Pinger_", 9}, {"Grunt_", 9}, {"Stalker_", 9}, {"plasma", 9}, {"Heavy_m", 9}, {"FY71alien", 9}, {"Pistol", 0}, {"SMGBullet", 1},
        {"kvolt", 1}, {"KVolt", 1}, {"typhoon", 1}, {"Scar", 2}, {"Grendel", 2}, {"FY71", 2}, {"shotgun", 3}, {"ShotgunShell", 3}, {"Sniper", 4}, {"Gauss", 4}, {"gauss", 4}, {"HeavyBullet", 5}, {"heavy_semi", 5},
        {"HMGBullet", 5}, {"rocket", 6}, {"swarmer", 6}, {"LTagGrenade", 7}, {"AGLGrenade", 7}, {"GrenadeLauncher", 7}, {"c4explosive", 8}, {"explosivegrenade", 10}, {"smokegrenade", 10}, {"flashbang", 10}};
    // (c3armi2) the user: they did not all match: the Grendel fires its own bullets or heavy ones, so the ammunition alone does not tell. The weapon's own name first; what is under the barrel by its ammunition
    static const struct { const char *n; signed char k; } N[] = {{"FY71alien", 9}, {"Pinger", 9}, {"Heavy_m", 9}, {"Stalker", 9}, {"Grunt", 9}, {"Lightning", 9}, {"plasma", 9}, {"Hammer", 0}, {"Nova", 0}, {"Revolver", 0},
        {"ajestic", 0}, {"Pistol", 0}, {"Feline", 1}, {"AY69", 1}, {"ay69", 1}, {"Volt", 1}, {"volt", 1}, {"Typhoon", 1}, {"SCAR", 2}, {"Grendel", 2}, {"FY71", 2}, {"Jackal", 3}, {"Marshall", 3}, {"DSG", 4}, {"Gauss", 4},
        {"60", 5}, {"70", 5}, {"HMG", 5}, {"JAW", 6}, {"warmer", 6}, {"LTag", 7}, {"ltag", 7}, {"AGL", 7}, {"C4", 8}, {"Detonator", 8}, {"FragGrenades", 10}, {"FlashBang", 10}, {"Flashbang", 10}, {"moke", 10}, {"EMP", 10}};
    if (wn[0] && strstr(wn, "Bow")) return -1; if (!nm[0] || strstr(nm, "Arrow")) return -1;
    if (strstr(nm, "_GrenadeLauncher")) return 7;
    int k = -1; for (unsigned i = 0; k < 0 && i < sizeof N / sizeof *N; i++) if (strstr(wn, N[i].n)) k = N[i].k;
    if (k >= 0) return (k == 1 || k == 2 || k == 5) && strncmp(nm, "typhoon", 7) && strstr(nm, "hotgun") ? 3 : k;
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (strstr(nm, T[i].n)) return T[i].k;
    return -1;
}
static int ov_c3_weapontex(VkCommandBuffer cb, int k, float x, float y, float w) {   // the picture, its middle at x, y, w the side of a long one on screen. cb NULL: only whether it can be drawn
    static const short P[11][2] = {{1136, 1144}, {1348, 1144}, {1560, 1144}, {1772, 1144}, {1600, 1972}, {1812, 1972}, {1064, 2000}, {1276, 2000}, {1764, 2276}, {360, 2332}, {1900, 318}};
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_HUD_WEAPON"); on = !(e && !strcmp(e, "0")); }
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; if (!on || k < 0 || k > 10 || !t || t->layout != 1 || t->w != 2048 || t->h < 2640) return 0;
    if (!cb) return 1;
    float sw = k == 10 ? 110.f : 212.f; ov_tsprite m = {0, -1, OVT_IDLE, P[k][0], P[k][1], sw, 86, 0, 0}; m.ox = -sw / 2 / t->scale; m.oy = -43.f / t->scale;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, w * t->scale / 212.f, 1.f);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); return 1;
}
static void ov_c3_aim_disc(VkCommandBuffer cb, const ov_theme *t, int edit) {   // (c3mira5) the user: the sight alone was lost on a bright scene: a thin circle and a faint dark ground under it, as large as the ring of the aim switch
    const ov_ctl *L = OV_LAYOUTS[t->layout]; float W = (float)g_sext.width, H = (float)g_sext.height, op = dm_overlay_opacity(); if (dm_c3_ctx_mask() != ~0u) return;
    for (int i = 0; i < OV_N; i++) { const ov_ctl *c = &L[i]; if (!ov_c3_aimbare(t, c) || ov_off(c) || (!edit && dm_overlay_hidden(dm_overlay_layout(), i)) || (dm_overlay_gone && dm_overlay_gone(t->layout, i))) continue;
        float b[4]; ov_box(c, W, H, b); float u = ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c) / t->scale, x = b[0];
        ov_sprite(cb, ov_c3_nano() ? SP_SDBLK : SP_SDCAP, x, b[1], 78.f * u, 0.45f * op); ov_sprite(cb, SP_AIMT, x, b[1], 80.f * u, 0.75f * op); }
}
static void ov_c3_own_under(VkCommandBuffer cb, const ov_theme *t, int edit) {
    if (!t) return; g_c3_drawedit = edit; ov_c3_aim_disc(cb, t, edit);
    const ov_ctl *L = OV_LAYOUTS[t->layout]; float W = (float)g_sext.width, H = (float)g_sext.height, op = dm_overlay_opacity();
    uint32_t hmask = dm_c3_hint_mask && !edit ? dm_c3_hint_mask() : 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    float beat = 0.5f + 0.5f * cosf((float)(fmod(tt, 0.8) / 0.8 * 6.2831853f));
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (!ov_c3_own(c) || ov_off(c) || (!edit && dm_overlay_hidden(dm_overlay_layout(), i)) || (dm_overlay_gone && dm_overlay_gone(t->layout, i))) continue;   // (c3occhio4) put in the cross: the eye stayed on the pad too
        float b[4]; ov_box(c, W, H, b); float R = ov_c3_keyR(t, i, c, W, H, b); int pr = dm_overlay_pressed(i, 0) != 0, ask = (hmask & (uint32_t)c->btn) != 0, dsoft = 0;
        { int dm_c3_det_step(void) __attribute__((weak)); if (c->btn == DM_BTN_ZR && dm_c3_det_step && dm_c3_det_step() == 1) { dsoft = !ask; ask = 1; } }   // (c3det3) the C4 in hand: the fire key (throws a charge) blinks, then the aim key (fires them)
        if (c->btn == DM_BTN_Y && ov_c3_reload_low()) ask = 1;   // (c3reload1) the clip nearly empty: the reload key blinks
        float a = pr ? 1.f : ask ? 0.45f + 0.55f * beat : op;
        g_ownsh = ov_c3_shaded(t); g_ownred = ask && !pr ? fmaxf(0.03f, dsoft ? ov_c3_detbeat() : beat) : 0.f; if (g_ownred > 0) a = dsoft ? op : 1.f;   // (c3rosso2) asked for: the ground beats in red, the picture stays
        if (c->btn == DM_BTN_R) {   // the cloak: a small white circle, blinking when the suit's energy is nearly gone
            static float k = 0; if (k <= 0) { const char *e = getenv("DM_C3_CLOAK_DOT_K"); k = e && atof(e) > 0 ? (float)atof(e) : 0.4f; }
            int en = dm_c3_energy ? dm_c3_energy() : -1; if (!pr && en >= 0 && en < DM_C3_EN_LOW) a *= 0.2f + 0.8f * beat;
            if (dm_c3_cloakst && dm_c3_cloakst() == 0) {   // (c3menu2) a crossed eye in a white ring, the ring as big as the circle's key
                float r = R * 0.55f;
                if (ov_c3_nano()) { ov_c3_keycap(cb, b[0], b[1], r * 1.14f, r * 1.14f, pr, a, op); ov_c3_shade(cb, 1, b[0], b[1], r * 1.14f, g_ownred); ov_sprite(cb, SP_EYEW, b[0], b[1], r * 1.06f, a); continue; }   // (c3nano1); (c3occhio6) the user: the eye as big and as thin as the other pictures (was 1.28)
                {   // (c3occhio6) the user: the eye in its ring stood out from the other keys: their square ground and thin rim (phone.png's cap), the eye alone on it
                  float fw = r * 1.14f * 0.92f, ga = 0.443f * 0.9f * op, so = fmaxf(2.f, R * 0.05f), cr = fw * 0.26f;
                  ov_block(cb, SP_BLACK, b[0] - fw + cr * 0.8f, b[1] + fw, b[0] + fw - cr * 0.8f, b[1] + fw + so, ga * 0.9f);
                  ov_sprite(cb, SP_SQCAP, b[0], b[1], fw, (pr ? fminf(1.f, ga * 1.5f) : ga));
                  
                  ov_c3_shade(cb, 1, b[0], b[1], fw, g_ownred);
                  ov_sprite(cb, SP_SQRIM, b[0], b[1], fw, 0.24f * op * (1.f - g_ownred)); if (g_ownred > 0 && !g_ownsh) ov_sprite(cb, SP_SQRIMR, b[0], b[1], fw, g_ownred);
                  ov_sprite(cb, SP_EYEW, b[0], b[1], r * 1.06f, a); if (pr) ov_sprite(cb, SP_GLOW, b[0], b[1], fw / 0.74f, 1.f); }
            } else { ov_sprite(cb, SP_RING, b[0], b[1], R * k, a); if (pr) ov_sprite(cb, SP_RING, b[0], b[1], R * k * 0.55f, a); }
        } else if (c->btn == DM_BTN_B && dm_c3_jcts && dm_c3_jcts()) {   // (c3jcs3) the old look, measured on the user's screenshot: a rounded frame, TAP, two chevrons up (mint), a thin line, one down (blue), SWIPE
            // (c3unico4) the user: longer, the Nanosuit's without its cut corners too, and an animation that is seen: that part of the key lights and (c3unico5: as the one
            // before, only much further; they ran through the key for a moment, "makes no sense") its arrows spring out past the key's edge and come back. All ready pictures. Before: c3jcs4 .. c3jcs13, c3salto1
            int64_t dm_c3_btn_down(uint64_t) __attribute__((weak)); int dn = dm_c3_btn_down ? dm_c3_btn_down(DM_BTN_A) != 0 : 0; /* (c3jcs7) the crouch the swipe sends: the key's own press is the jump's (B) and never showed it */
            int nn = ov_c3_nano(), up = pr && !dn; float fw = R * 0.92f, fh = fw * C3T_K, yl = b[1] + C3T_LINE * fh, u = R * 0.56f, st = R * 0.505f, rest = 1.f - g_ownred;
            float ga = nn ? 0.51f * op : 0.443f * 0.9f * op;   // the grounds of the other keys (c3fondo1, c3nano1)
            if (!nn) ov_block(cb, SP_BLACK, b[0] - fw * 0.79f, b[1] + fh, b[0] + fw * 0.79f, b[1] + fh + fmaxf(2.f, R * 0.05f), ga * 0.9f);
            ov_sprite(cb, nn ? SP_TLBLK : SP_TLCAP, b[0], b[1], fw, ga); ov_c3_shade(cb, 3, b[0], b[1], fw, g_ownred);
            // how far each way's arrows are out (0 .. 1, a little over at first): out in 0.13 s, there while held (0.30 s at least: a tap is short), back in 0.16 s
            static double t0[2] = {-9, -9}, t1[2] = {-9, -9}; static int was[2]; int act[2] = {up, dn}; float lit[2], beat6 = R * 0.025f * (0.5f - 0.5f * cosf((float)(fmod(tt, 1.6) / 1.6 * 6.2831853)));
            for (int w = 0; w < 2; w++) {
                if (act[w] && !was[w]) { t0[w] = tt; if (t1[!w] > tt) t1[!w] = tt; }   // the other way's come back at once
                if (act[w]) t1[w] = fmax(tt, t0[w] + 0.30);
                was[w] = act[w]; float o = fminf(1.f, (float)(tt - t0[w]) / 0.13f) - 1.f, c = tt > t1[w] ? fmaxf(0.f, 1.f - (float)(tt - t1[w]) / 0.16f) : 1.f;
                lit[w] = tt < t0[w] ? 0.f : (1.f + 2.4f * o * o * o + 1.4f * o * o) * c * c * (3.f - 2.f * c); }
            for (int w = 0; w < 2; w++) if (lit[w] > 0) ov_sprite(cb, w ? SP_TLDN : SP_TLUP, b[0], b[1], fw, 0.70f * fminf(1.f, lit[w]));
            ov_sprite(cb, nn ? SP_TLRIMM : SP_TLRIM, b[0], b[1], fw, (nn ? lit[0] + lit[1] > 0 ? 1.f : 0.58f * a : a * 0.22f) * rest); if (g_ownred > 0 && !g_ownsh) ov_sprite(cb, SP_TLRIMR, b[0], b[1], fw, g_ownred);
            if (!nn && (pr || dn)) ov_sprite_wh(cb, SP_GLOW, b[0], b[1], fw / 0.74f, fh / 0.74f, 1.f);   // (c3croce2) the cyan outline the other keys have when pressed
            for (int w = 0; w < 2; w++) for (int k = 0; k < (w ? 1 : 2); k++) {   // the arrows, white while out; of the jump's two the upper one goes further
                int on = lit[w] > 0.02f; float y0 = w ? b[1] + R * 0.814f : b[1] - R * 0.42f - st * k, go = beat6 * (on ? 0.f : 1.f) + R * (w || k ? 0.62f : 0.40f) * lit[w];
                ov_sprite(cb, w ? (nn || on ? SP_CHVDW : SP_CHVDB) : (nn || on ? SP_CHVUW : SP_CHVUM), b[0], y0 + (w ? go : -go), u, fmaxf(a, fminf(1.f, lit[w]))); }
            ov_block(cb, nn ? SP_WHITE : SP_MINT, roundf(b[0] - R * 0.42f), roundf(yl), roundf(b[0] + R * 0.42f), roundf(yl) + fmaxf(2.f, roundf(R * 0.022f)), a * 0.5f);
        } else if (c->btn == DM_BTN_B) {   // the jump: a dot, 4 arrows up (jump, mint) and 4 down (crouch, amber), the nearest the brightest
            float lw = fmaxf(2.f, R * 0.10f), hw = R * 0.34f, hh = R * 0.22f, st = R * 0.42f, y0 = R * 0.40f;
            ov_sprite(cb, SP_RING, b[0], b[1], R * 0.12f, fmaxf(a, 0.6f));
            int64_t dm_c3_btn_down(uint64_t) __attribute__((weak)); int dn = dm_c3_btn_down ? dm_c3_btn_down(DM_BTN_A) != 0 : 0; /* (c3jcs7) the crouch the swipe sends: the key's own press is the jump's (B) and never showed it */
            for (int k = 0; k < 4; k++) {
                float al = a * (1.f - 0.2f * k), yu = b[1] - y0 - k * st, yd = b[1] + y0 + k * st;
                ov_c3_line(cb, (ov_c3_nano() ? SP_WHITE : SP_MINT), b[0] - hw, yu, b[0], yu - hh, lw, pr && !dn ? 1.f : al); ov_c3_line(cb, (ov_c3_nano() ? SP_WHITE : SP_MINT), b[0], yu - hh, b[0] + hw, yu, lw, pr && !dn ? 1.f : al);
                ov_c3_line(cb, (ov_c3_nano() ? SP_WHITE : SP_AMBER), b[0] - hw, yd, b[0], yd + hh, lw, dn ? 1.f : al); ov_c3_line(cb, (ov_c3_nano() ? SP_WHITE : SP_AMBER), b[0], yd + hh, b[0] + hw, yd, lw, dn ? 1.f : al);
            }
        } else if (c->btn == DM_BTN_ZR) {   // the fire: a ring in the arrow's colour and its sign; a gun: white with a bullet
            int lock = !edit && ov_c3_lock_ctl(L) == i;   // (c3sparolucch1) the padlock comes over it (ov_c3_use_theme)
            char nm[48] = ""; if (dm_c3_ammo_name) dm_c3_ammo_name(nm, sizeof nm);
            int ar = strstr(nm, "Arrow") != NULL, ex = strstr(nm, "ExplosiveArrow") || strstr(nm, "Thermite"), el = strstr(nm, "ElectricArrow") != NULL, ab = strstr(nm, "AirBurstArrow") != NULL;
            int col = !ar ? SP_WHITE : ov_c3_ammo_col(nm); (void)ex; (void)el; (void)ab;   // (c3giro7) the crosshair arcs' colour
            float rr = R * 0.96f * (pr ? 1.06f : 1.f);
            
            {   // (c3sparo3) the user: round in both looks, and the plain circle lacked something: a sight, on the look's own ground; Colour in white. (c3storto2) ready pictures: three draws
                int nn = ov_c3_nano(); float rg = rr * 0.92f, ra = pr || (g_ownred > 0 && !dsoft) ? 1.f : fminf(1.f, op * 1.35f); if (!nn) ra *= 0.92f;
                ov_sprite(cb, nn ? SP_SDBLK : SP_SDCAP, b[0], b[1], rg, (nn ? 0.51f : 0.40f) * op); ov_c3_shade(cb, 2, b[0], b[1], rg, g_ownred * 1.2f);
                float sa = 1.f - (1.f - ra) * (1.f - ra); if (nn && !pr && g_ownred <= 0) sa = 0.72f * op;   /* the ring at rest as faint as the keys' edges */ ov_sprite(cb, nn ? SP_SIGHTM : SP_SIGHT, b[0], b[1], rg * 1.10f, sa * (g_ownsh ? 1.f : 1.f - g_ownred)); if (g_ownred > 0 && !g_ownsh) ov_sprite(cb, SP_SIGHTR, b[0], b[1], rg * 1.10f, sa * fminf(1.f, g_ownred * 1.2f)); }   // (c3det4) one fades into the other
            if (lock) {} else if (!ar) { if (!ov_c3_firetex(cb, b[0], b[1], rr * 1.42f, a)) ov_sprite(cb, SP_BULLET, b[0], b[1], R * 1.12f, a);   // the round and its muzzle flash (devtools/c3_key_style.py); a sheet without them: a bullet
            } else {   // (c3arcopic1) no arrows left: the same picture in grey (c3zerofrecce1: it was the ring alone)
                int dm_c3_ammo(int *, int *, int *, int *) __attribute__((weak)); int cl, sz, rs, wp, some = edit || !dm_c3_ammo || !dm_c3_ammo(&cl, &sz, &rs, &wp) || (sz > 0 ? cl : 0) + rs > 0;
                if (!ov_c3_arrowtex(cb, nm, 0, !some, b[0], b[1], rr * 1.58f, some ? a : a * 0.85f) && some) ov_c3_arrowpic(cb, col, nm, b[0], b[1], R * 0.84f, a); }
        }
    }
}
static void ov_c3_r3left_draw(VkCommandBuffer cb, const ov_theme *t) {   // (c3giro1, the theme's texture bound) the bow asks R3: the R3 key's own look by the left stick, beating
    float W = (float)g_sext.width, H = (float)g_sext.height, r3[3]; if (!t || g_c3_drawedit || !dm_c3_r3left || !dm_c3_r3left(W, H, r3)) return;
    const ov_ctl *L = OV_LAYOUTS[t->layout]; int i = 0; for (; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_RS) break; if (i == OV_N) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); float bz = 0.5f - 0.5f * cosf((float)(fmod((double)ts.tv_sec + ts.tv_nsec / 1e9, 0.8) / 0.8 * 6.2831853f));
    float kc = ov_band_h(W, H) / t->dh * dm_overlay_scale(), w = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { w = t->sp[j].w / t->scale * kc / 2; break; }
    if (w > 0) kc *= r3[2] / w * 1.2f;
    if (ov_c3_redask(cb, t, i, 0, r3[0], r3[1], kc, bz, 0.35f + 0.65f * bz)) return;   // (c3rosso2)
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) ov_tsp(cb, t, &t->sp[j], r3[0], r3[1], kc, 0.35f + 0.65f * bz);
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_HELD) ov_tsp(cb, t, &t->sp[j], r3[0], r3[1], kc, bz);
}
// nx2arm-c3: the back key of the menus' pads: a round key with a left arrow (front_android.c presses B while it is held)
static void ov_c3_wheel_disc(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *s, float x, float y, float d, float alpha);
static int c3_back_env(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_BACK"); v = e && atoi(e) > 0; } return v; }   // (patch-c3senzafreccia1) the menus' own back key: off (B is on the menu pads), DM_C3_BACK=1 brings it back
static int ov_c3_back_shown(void) { uint32_t m = dm_c3_ctx_mask(); return c3_back_env() && m != ~0u && (m & DM_BTN_B) && !(m & DM_BTN_MINUS) && (m & (1u << 8)); }   // (the pause in play only: not the title or the main menu; not the weapon / suit menus, which have their own)
// the theme's square back key (c3back, the one the weapon and suit menus show), drawn with the theme's texture bound; the procedural one below is its stand-in
static void ov_c3_back_theme(VkCommandBuffer cb, const ov_theme *t) {
    if (!ov_c3_back_shown()) return;
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 16 && t->sp[j].state == OVT_IDLE) {   // c3back (the weapon menu's back arrow; OV_N + 9 was c3g_freccia, the bow's arrow group)
        float o[3]; ov_c3_back_box((float)g_sext.width, (float)g_sext.height, o); ov_c3_wheel_disc(cb, t, &t->sp[j], o[0], o[1], o[2] * 2.3f, 0.95f); return; }
}
static int ov_c3_back_has_theme(const ov_theme *t) { if (t) for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 16) return 1; return 0; }
static void ov_c3_back_draw(VkCommandBuffer cb) {
    if (!ov_c3_back_shown()) return;
    float o[3]; ov_c3_back_box((float)g_sext.width, (float)g_sext.height, o); float r = o[2], op = dm_overlay_opacity();
    ov_sprite(cb, SP_KEY, o[0], o[1], r * 1.18f, 0.85f * op + 0.15f);
    float L = r * 0.95f, tx = o[0] - L / 2, hh = r * 0.42f, sw = L * 0.45f;   // the head: a triangle of thin columns, the tip on the left; then the shaft
    for (int k = 0; k < 14; k++) { float f = (k + 1) / 14.0f, x0 = tx + sw * k / 14.0f; ov_block(cb, SP_WHITE, x0, o[1] - hh * f, x0 + sw / 14.0f + 0.5f, o[1] + hh * f, 0.95f); }
    ov_block(cb, SP_WHITE, tx + sw * 0.9f, o[1] - hh * 0.28f, tx + L, o[1] + hh * 0.28f, 0.95f);
}
static void ov_c3_use_under(VkCommandBuffer cb, const ov_ctl *L) {
    int dm_c3_use_state(void), dm_c3_use_fixed(void);
    if (!dm_c3_sw || !dm_c3_use_fixed() || dm_c3_ctx_mask() != ~0u) return;
    int ring = dm_c3_sw(C3SW_USERING), key = dm_c3_sw(C3SW_USEKEY); if (!ring && !key) return;
    float u[3]; if (!ov_c3_pop_box(L, (float)g_sext.width, (float)g_sext.height, 0, u)) return;
    int us = dm_c3_use_state(); struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    float ph = 0.5f + 0.5f * cosf((float)fmod((double)ts.tv_sec + ts.tv_nsec / 1e9, 0.6) / 0.6f * 6.2831853f);
    if (key) {
        ov_sprite(cb, SP_KEY, u[0], u[1], u[2], 0.90f);
        if (us) ov_sprite(cb, SP_RDISC, u[0], u[1], u[2] * 0.93f, 0.25f + 0.65f * ph);
        if (g_ov.gl) { const char *s = "USE"; float w1 = ov_fps_len(s, 1), kk = fminf(u[2] * 0.62f / (float)g_ov.gl, w1 > 0 ? u[2] * 1.30f / w1 : 1);
            ov_fps_text(cb, 2, s, u[0] - ov_fps_len(s, kk) / 2, u[1] - (float)g_ov.gl * kk / 2, kk); }
    } else {
        if (!us) ov_sprite(cb, SP_RING, u[0], u[1], u[2], 0.70f);
        else ov_sprite(cb, SP_DISC, u[0], u[1], u[2], 0.40f + 0.40f * ph);
    }
}
static int g_c3_gwas; static int64_t g_c3_gt0;   // (patch-c3grab1) AFFERRA shown in the last frame, and since when
// (c3manobordo1) the hand gets the other keys' cap of the look in use under it, steady while the hand beats. A sheet without that cap (the tablet's): the hand alone, as before
static int ov_c3_use_cap(VkCommandBuffer cb, const ov_theme *t, float x, float y, float k, float a) {
    const ov_ctl *L = OV_LAYOUTS[t->layout];
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_C3_BTN_USE)
        for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { ov_tsp(cb, t, &t->sp[j], x, y, k, a); return 1; }
    return 0;
}
// (c3raccogli1) the weapon on the ground in place of the hand, tilted, muzzle up and left (devtools/c3_pickup_icons.py: two rows of 208 px cells under the sheet). 0: not a
// weapon, or a sheet without them: the hand as before. DM_C3_PICK_WEAPON=0 off
static int g_c3_hints0 = -1;   // (c3raccogli3) the written hints as this start has them (a change in the menu counts from the next one)
static int ov_c3_picktex(VkCommandBuffer cb, const ov_theme *t, float x, float y, float k, float a) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_PICK_WEAPON"); on = !(e && !strcmp(e, "0")); }
    void dm_c3_pick_name(char *, int) __attribute__((weak)); if (!on || !dm_c3_pick_name || !t || t->layout != 1 || t->w != 2048 || t->h < 3060) return 0;
    if (g_c3_hints0) return 0;   // (c3raccogli3) the user: only with the written hints off; with them
      // on, the text shows the hand and the button must match it. As read at the start, like the text itself (hle_fs.c)
    char wn[32]; dm_c3_pick_name(wn, sizeof wn);
    static int64_t seen, from; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000; static int last = -1; if (ms - seen > 100) { from = ms; last = -1; } seen = ms;
    if (!wn[0] && last < 0) return ms - from < 150;   // the button just came and the prompt is not read yet: an empty key for a moment, not the hand flashing before the weapon
    int w = wn[0] && strcmp(wn, "None") ? ov_c3_wkind("x", wn) : last;   // ("None": the prompt closing)   // (c3raccogli2) the prompt is going: the weapon stays until the button goes, no hand after it
    if (wn[0]) { static char was[32]; if (strcmp(was, wn)) { snprintf(was, sizeof was, "%s", wn); static int nl; if (nl++ < 100) VKLOG("[c3racc] on the ground: '%s', picture %d", wn, w); } }
    static int64_t other; if (w >= 0 && w <= 10 && (!wn[0] || strcmp(wn, "use"))) other = 0;
    if (wn[0] && !strcmp(wn, "use") && last >= 0) { if (!other) other = ms; if (ms - other < 400) w = last; }   // something else for 0.4 s: only then the hand
    if (w < 0 || w > 10) { last = -1; return 0; }
    last = w;
    ov_tsprite m = {0, -1, OVT_IDLE, w % 9 * 208, 2644 + w / 9 * 208, 208, 208, 0, 0}; m.ox = -104.f / t->scale; m.oy = -104.f / t->scale;
    ov_tsp(cb, t, &m, x, y, k * 184.f * 0.94f / 208.f, a); return 1;
}
static void ov_c3_use_theme(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *const c3s[5]) {   // (patch-c3use2; the theme's texture bound)
    if (g_c3_hints0 < 0) g_c3_hints0 = dm_c3_hints_saved && dm_c3_hints_saved();
    int dm_c3_use_state(void), dm_c3_grab_state(void), dm_c3_use_fixed(void); int us = c3s[0] ? dm_c3_use_state() : 0, gs = c3s[2] ? dm_c3_grab_state() : 0; float p0 = ov_c3_pulse(0, us);
    int fx = c3s[0] && dm_c3_use_fixed() && dm_c3_ctx_mask() == ~0u;   // (patch-c3fixy2) the button stays, dimmed, with no prompt
    if (!gs) g_c3_gwas = 0;   // (patch-c3grab1) gone: the next one pops in again
    { const ov_ctl *LL = OV_LAYOUTS[t->layout]; int z = us == 3 && c3s[4] && !g_c3_drawedit ? ov_c3_lock_ctl(LL) : -1;   // (c3sparolucch1) as large as the fire key's circle; a fixed hand stays in its place, dimmed
      if (z >= 0) { float zb[4], WW = (float)g_sext.width, HH = (float)g_sext.height; ov_box(&LL[z], WW, HH, zb); uint32_t dm_c3_touch_btn(void) __attribute__((weak)); int pr = dm_c3_touch_btn && (dm_c3_touch_btn() & DM_BTN_Y);
          ov_tsp(cb, t, c3s[4], zb[0], zb[1], ov_c3_keyR(t, z, &LL[z], WW, HH, zb) * 1.68f * (pr ? 1.1f : 1.f) * t->scale / c3s[4]->w, 1.f); us = 0; } }
    if (!us && !gs && !fx) return;   // (c3pop4: the pulse sees the pop-up go, so each one starts lit)
    const ov_ctl *L = OV_LAYOUTS[t->layout]; float W = (float)g_sext.width, H = (float)g_sext.height, u[3];
    float k = ov_band_h(W, H) / t->dh * dm_overlay_scale(); { const ov_ctl *uc = ov_c3_use_ctl(L); if (uc) k *= ov_cscale(uc); else for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_Y) { k *= ov_cscale(&L[i]); break; } }   // Y's size (patch-c3sep2: the usa control's)
    int on0 = ov_c3_blink(0, us), on1 = ov_c3_blink(1, gs);   // (patch-c3use4 / c3use7) blinks like the asked buttons, from its appearance
    if ((us || (fx && !(gs && ov_c3_use_ctl(L)))) && ov_c3_pop_box(L, W, H, 0, u)) {   // (an enemy's hand comes in the same place: not over a dimmed one)
        static int soft = -1; if (soft < 0) { const char *e = getenv("DM_C3_SOFT"); soft = !(e && !strcmp(e, "0")); }
      if (fx && dm_c3_sw && dm_c3_sw(C3SW_USEKEY)) { (void)0; }   // nx2arm-c3: the key is drawn before the theme pass (ov_c3_use_under: the procedural texture's sprites)
      else if (fx && dm_c3_sw && dm_c3_sw(C3SW_USERING)) { if (us) ov_tsp(cb, t, c3s[us == 3 && c3s[4] ? 4 : us == 2 && c3s[1] && !(dm_c3_sw && dm_c3_sw(C3SW_HAND)) ? 1 : 0], u[0], u[1], k, 1.f); }   // the circle under it: ov_c3_use_under
      else {
      int cap = ov_c3_use_cap(cb, t, u[0], u[1], k, us ? 0.9f : 0.35f);
      if (fx && us && soft && cap && ov_c3_redcap(cb, t, u[0], u[1], 184.f / t->scale * k, (p0 - 0.4f) / 0.6f)) p0 = 1.f;   // (c3rosso3) Fixed: always there, so with something to use it beats in red as the other asked keys. The pop-up (there only then) as before
      float ha = !us ? 0.35f : 1.f; (void)p0; (void)on0;   // the pop-up for a weapon, an action or the padlock stays still: only an enemy's beats (below)
      if (!(cap && (us == 1 || us == 2) && ov_c3_picktex(cb, t, u[0], u[1], k, ha)))   // (c3raccogli1)
      ov_tsp(cb, t, c3s[us == 3 && c3s[4] ? 4 : us == 2 && c3s[1] && !(dm_c3_sw && dm_c3_sw(C3SW_HAND)) ? 1 : 0], u[0], u[1], k * (cap ? 0.76f : 1.f), ha); } }   // (c3pop2: 3 = VIOLA; c3fixy2: 0.35 = no prompt)
    // (patch-c3grab1) AFFERRA (by ZR; c3use8: "Y" on a person) is there only a moment: bigger (DM_C3_GRAB_SCALE, default 1.35 x), it pops in (1.6 x shrinking
    // to its size in 0.25 s) and beats twice a second, a little bigger and brighter at each beat
    static float gsc = -1; if (gsc < 0) { const char *e = getenv("DM_C3_GRAB_SCALE"); gsc = e && atof(e) > 0 ? (float)atof(e) : 1.35f; }
    (void)on1;
    if (gs && ov_c3_pop_box(L, W, H, 1, u)) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        if (!g_c3_gwas) g_c3_gt0 = ms; g_c3_gwas = 1;
        float tt = (float)(ms - g_c3_gt0), q = tt < 250.f ? 1.f - tt / 250.f : 0.f, pop = 1.f + 0.6f * q * q;
        float ph = 0.5f + 0.5f * cosf(fmodf(tt, 500.f) / 500.f * 6.2831853f);
        const ov_tsprite *gsp = gs == 2 && c3s[3] ? c3s[3] : c3s[2]; float gk = 1.f;
        static int r3i = -1; if (r3i < 0) { const char *e = getenv("DM_C3_GRAB_R3ICON"); r3i = e && atoi(e) ? 1 : 0; }   // (patch-c3grab3) the R3 icon only if asked
        ov_tsprite knife;
        if (dm_c3_sw && dm_c3_sw(C3SW_HAND) && c3s[0]) gsp = c3s[0];   // nx2arm-c3 (beta): one hand for every action
        else if (gs == 1 && r3i) {   // (patch-c3grab4) R3 "special" (silent kill): only the knife of the R3 button's icon (its bottom right: 42 x 42 texels from 76, 64 of the
            int ri = -1; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_RS) { ri = i; break; }   // 136 x 136 icon), as big as the pop-up's picture
            for (int j = 0; ri >= 0 && j < t->n; j++) if (t->sp[j].ctl == ri && t->sp[j].state == OVT_IDLE && t->sp[j].w >= 120) {
                float sc = t->sp[j].w / 136.f; knife = t->sp[j]; knife.u += 76 * sc; knife.v += 64 * sc; knife.w = knife.h = 42 * sc;
                if (ov_c3_nano()) { knife.u = 1000; knife.v = 70; knife.w = knife.h = 42; }   // (c3nano2) the Nanosuit sheet has the knife alone, its R3 key has an edge of its own
                knife.ox = knife.oy = -knife.w / 2 / t->scale; gk = c3s[2]->w * 0.8f / knife.w; gsp = &knife; }
        }
        static int an = -1; if (an < 0) { const char *e = getenv("DM_C3_GRAB_ANIM"); an = e && atoi(e); }   // (c3manoferma1) the user: only the light beats, the hand as big as the use one and still (its touch area as before). DM_C3_GRAB_ANIM=1: it pops in and swells
        int cap = ov_c3_use_cap(cb, t, u[0], u[1], k * (an ? gsc * pop * (1.f + 0.08f * ph) : 1.f), 0.9f);
        if (cap) gk *= gsp == c3s[0] ? 0.76f : 0.88f;   // (c3manobordo1) inside the key's edge
        // the user: the hand still and white, its edge beats: light blue for a silent kill (R3 "special"), red for a kick (the same key) and to grab ("use" on a person)
        int dm_c3_silent_is(void) __attribute__((weak));
        int ed = cap && ov_c3_edge(cb, t, gs == 1 && (!dm_c3_silent_is || dm_c3_silent_is()), u[0], u[1], 184.f / t->scale * k * (an ? gsc * pop * (1.f + 0.08f * ph) : 1.f), 0.5f + 0.5f * cosf(fmodf(tt, 800.f) / 800.f * 6.2831853f));
        ov_tsp(cb, t, gsp, u[0], u[1], k * gk * (an ? gsc * pop * (1.f + 0.08f * ph) : 1.f), ed ? 1.f : 0.55f + 0.45f * ph);
    } else g_c3_gwas = 0;
}
// patch-c3wheel1 (NxBridge, Crysis 3): the actions' wheel (front_android.c dm_c3_wheel; overlay_layout.h ov_c3_wheel_*). Open: the theme's dark disc (c3w_fondo)
// with the five actions in a circle, each in its own button's look (key cap and icon); the one chosen bigger, in its pressed look and in a green ring (c3w_sel),
// its name in the middle; an action the game asks for pulses in the ring. Shut: the wheel's button shows the last action small at its corner (a tap does it again)
int dm_c3_wheel(int *sel, int *last) __attribute__((weak));
int dm_c3_wheel_items(int *out) __attribute__((weak));   // (patch-c3wsel1) front_android.c: the controls in the wheel, clockwise from the top
static int ov_c3_wheel_list(int *ci) { return dm_c3_wheel_items ? dm_c3_wheel_items(ci) : 0; }
static const char *ov_c3_wheel_label(int ctl) {   // (patch-c3wsel1) the name in the middle (the counter's letters: OV_FPS_CHARS, no H, K, Z)
    static const char *const nm[][2] = {{"dpad_up", "VISORE"}, {"nightvis", "NANOVISIONE"}, {"dpad_right", "TIPO GRANATA"}, {"weaponmenu", "MENU ARMI"}, {"dpad_left", "MODO FUOCO"},
        {"dpad_down", "ARCO"}, {"grenade", "GRANATA"}, {"a", "ACCOVACCIATI"}, {"b", "SALTO"}, {"x", "CAMBIO ARMA"}, {"y", "RICARICA"}, {"l", "ARMATURA"}, {"r", "MANTELLO"},
        {"zl", "MIRA"}, {"zr", "FUOCO"}, {"ls", "CORSA"}, {"rs", "CORPO A CORPO"}, {"minus", "NANOSUIT"}, {"plus", "CRYSIS MENU"}};
    if (ctl < 0 || ctl >= OV_N) return "";
    for (unsigned k = 0; k < sizeof nm / sizeof *nm; k++) if (!strcmp(OV_CTLS[ctl].name, nm[k][0])) return nm[k][1];
    static char up[32]; const char *l = OV_CTLS[ctl].label; int n = 0;
    for (; l && *l && n < 31; l++) { char c = *l >= 'a' && *l <= 'z' ? (char)(*l - 32) : *l; if (strchr(OV_FPS_CHARS, c)) up[n++] = c; }
    up[n] = 0; return up;
}
static int g_weyen; static float g_weye[8][4];   // (c3occhio4) the cloak's eye in the cross, drawn later with the procedural texture: x, y, half width, alpha
static int g_c3w_open, g_c3w_sel; static float g_c3w_g[4];   // for the name (ov_c3_wheel_name, with the procedural texture)
static void ov_c3_wheel_look(VkCommandBuffer cb, const ov_theme *t, int ctl, int held, int icon_only, float x, float y, float d, float alpha) {   // control ctl's look, its key cap d pixels wide
    int cap = -1, hs = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ctl) { if (cap < 0 && t->sp[j].state == OVT_IDLE) cap = j; if (t->sp[j].state == OVT_HELD) hs = 1; }
    if (cap < 0 || t->sp[cap].w <= 0) return;
    float kk = d * t->scale / t->sp[cap].w; int want = held && hs ? OVT_HELD : OVT_IDLE, first = 1;
    if (icon_only && want == OVT_HELD) { int nh = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ctl && t->sp[j].state == OVT_HELD) nh++; if (nh < 2) want = OVT_IDLE; }   // (c3centro1) the weapon key and the weapon menu have only the key cap when held: the centre drew nothing, so their idle look (cap + icon)
    int xp = ov_c3_isexpl(&OV_LAYOUTS[t->layout][ctl]); if (xp) ov_c3_expl_q(x, y, d, alpha);   // (c3giro4) its icon drawn later
    int eye = OV_LAYOUTS[t->layout][ctl].btn == DM_BTN_R && dm_c3_cloakst && dm_c3_cloakst() == 0; if (eye && g_weyen < 8) { float *q = g_weye[g_weyen++]; q[0] = x; q[1] = y; q[2] = d * 0.50f; q[3] = alpha; }   // (c3occhio4) the pad shows the eye, not the theme's picture: here too
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ctl && t->sp[j].state == want) {
        if ((xp || eye) && !first) continue;
        if (icon_only && first) { first = 0; continue; }   // (the first layer is the key cap)
        first = 0; ov_tsp(cb, t, &t->sp[j], x, y, kk, alpha);
    }
}
static void ov_c3_wheel_disc(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *s, float x, float y, float d, float alpha) {   // a centred sprite d pixels wide
    if (s && s->w > 0) ov_tsp(cb, t, s, x, y, d * t->scale / s->w, alpha);
}
int dm_c3_zl(int *sel) __attribute__((weak));
static void ov_c3_zl_hints(VkCommandBuffer cb, const ov_theme *t) {   // nx2arm-c3 (c3mirino2): the finger on the aim button: the 4 actions round it (as the wheel's places), the swiped one lit in a ring
    int sel = -1; if (!dm_c3_zl || !dm_c3_zl(&sel)) return;
    const ov_ctl *L = OV_LAYOUTS[t->layout]; int zc = -1; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_ZL) { zc = i; break; }
    if (zc < 0) return;
    // (c3mirino3) one hint only: the visor's icon above the aim button (swipe up), ringed once the finger has swiped
    int vc = -1; for (int i = 0; i < OV_N; i++) if (!strcmp(L[i].name, "dpad_up")) { vc = i; break; }
    if (vc < 0) return;
    const ov_tsprite *bg = NULL, *ring = NULL; for (int j = 0; j < t->n; j++) { if (t->sp[j].ctl == OV_N + 11) bg = &t->sp[j]; else if (t->sp[j].ctl == OV_N + 12) ring = &t->sp[j]; }
    float W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(&L[zc], W, H, b); float r = fminf(b[2], b[3]);
    int s = sel >= 0; float x = b[0], y = b[1] - r * 2.0f, d = r * (s ? 1.25f : 0.95f);
    ov_c3_wheel_disc(cb, t, bg, x, y, d * 1.05f, s ? 0.95f : 0.8f);
    if (s) ov_c3_wheel_disc(cb, t, ring, x, y, d * 1.35f, 1.f);
    ov_c3_wheel_look(cb, t, vc, s, 0, x, y, d, s ? 1.f : 0.85f);
}
int dm_c3_zr(int *pct) __attribute__((weak));
float dm_c3_zr_r(void) __attribute__((weak));
static void ov_c3_zr_hint(VkCommandBuffer cb, const ov_theme *t) {   // nx2arm-c3 (c3zr1): the finger pushing up on the fire button: the aim's icon grows above it, ringed once on
    int pct = 0; if (!dm_c3_zr || !dm_c3_zr(&pct)) return;
    const ov_ctl *L = OV_LAYOUTS[t->layout]; int zr = -1, zl = -1; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON) { if (L[i].btn == DM_BTN_ZR) zr = i; else if (L[i].btn == DM_BTN_ZL) zl = i; }
    if (zr < 0 || zl < 0) return;
    const ov_tsprite *bg = NULL, *ring = NULL; for (int j = 0; j < t->n; j++) { if (t->sp[j].ctl == OV_N + 11) bg = &t->sp[j]; else if (t->sp[j].ctl == OV_N + 12) ring = &t->sp[j]; }
    float W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(&L[zr], W, H, b); float r = fminf(b[2], b[3]), p = (float)pct / 100.f, on = pct >= 100;
    if (ring && dm_c3_zr_r) ov_c3_wheel_disc(cb, t, ring, b[0], b[1], 2.f * dm_c3_zr_r() * fmaxf(b[2], b[3]), on ? 1.f : 0.3f + 0.5f * p);   // (c3zrsw2) the slide's ring round the fire button: faint while sliding, full once the aim is on
    float x = b[0], y = b[1] - r * 2.3f, d = r * (0.7f + 0.5f * p);
    ov_c3_wheel_disc(cb, t, bg, x, y, d * 1.05f, 0.5f + 0.45f * p);
    if (on) ov_c3_wheel_disc(cb, t, ring, x, y, d * 1.35f, 1.f);
    ov_c3_wheel_look(cb, t, zl, on, 0, x, y, d, 0.35f + 0.65f * p);
}
static int ov_c3_arrowtex(VkCommandBuffer cb, const char *nm, int tip, int none, float x, float y, float d, float a);
static uint32_t ov_c3_wheel_ask(uint64_t btn) {   // (c3wheelask2) the bits a wheel item lights for: its Switch button, or its own action bit (loader.c gives the weapon
    // menu's and night vision's asks their own bits 18 and 17: the wheel kept only the 16 Switch buttons, so they never pulsed there; the logs 011624 and 012559)
    return (uint32_t)btn & (0xffffu | DM_C3_MACROS);
}
// (c3croce4) the user: the open cross took too much of the view. Round the wheel's key (the look's own key, not a ring) the four actions, small pictures; dragged, they become
// four keys of the look close to it, the chosen one in the look's lit key. The key shows a ring of four dots (a quick tap does the last action again)
// in the actions' colours (ov_c3_wheel_dots, with the procedural texture), white in the Nanosuit look
static struct { int on, sp[4]; float x, y, d, a; } g_wdot;
static int ov_c3_wheel_col(const char *nm) {   // a control's picture's main colour (Colour look)
    static const struct { const char *n; int sp; } T[] = {{"a", SP_RED}, {"b", SP_BLUE}, {"x", SP_AMBER}, {"l", SP_GREEN}, {"r", SP_ACCENT}, {"ls", SP_BLUE}, {"rs", SP_BLUE}, {"plus", SP_ACCENT}, {"minus", SP_ACCENT},
        {"grenade", SP_ORANGE}, {"nightvis", SP_GREEN}, {"weaponmenu", SP_BLUE}, {"dpad_up", SP_VIOLET}, {"dpad_down", SP_GREEN}, {"dpad_left", SP_ORANGE}, {"dpad_right", SP_ORANGE}};
    if (!strcmp(nm, "r") && dm_c3_cloakst && dm_c3_cloakst() == 0) return SP_WHITE;   // (c3occhio4, c3occhio7) as the eye
    for (unsigned k = 0; k < sizeof T / sizeof *T; k++) if (!strcmp(nm, T[k].n)) return T[k].sp;
    return SP_WHITE;
}
static void ov_c3_wheel_key(VkCommandBuffer cb, const ov_theme *t, int wi, int ctl, int lit, float key, float x, float y, float d, float alpha) {   // ctl's picture on the look's key (the wheel's own caps), key 0..1: how much of the cap shows
    const ov_tsprite *c = NULL; int layers = 0; for (int j = 0; j < t->n; j++) { if (t->sp[j].ctl == wi && !c && t->sp[j].state == (lit ? OVT_HELD : OVT_IDLE)) c = &t->sp[j]; if (t->sp[j].ctl == ctl && t->sp[j].state == OVT_IDLE) layers++; }
    int melee = ctl >= 0 && layers == 1 && t->layout == 1 && t->w == 2048 && t->h >= 2500 && !strcmp(OV_LAYOUTS[t->layout][ctl].name, "rs");   // (c3arco1) the melee key's picture and tile are one sprite: small, it was a dark dot. Its picture alone is at 1900, 2360 of the skin's sheets
    if (melee) { layers = 2; }
    if (key > 0.01f && (lit || layers != 1)) ov_c3_wheel_disc(cb, t, c, x, y, d, alpha * key);
    if (melee) { ov_tsprite m = {ctl, -1, OVT_IDLE, 1900, 2360, 140, 140, 0, 0}; m.ox = m.oy = -70.f / t->scale; ov_tsp(cb, t, &m, x, y, d * 0.76f * t->scale / 140.f, alpha); return; }
    if (ctl >= 0) ov_c3_wheel_look(cb, t, ctl, 0, layers > 1, x, y, layers > 1 ? d : d * 0.80f, alpha);   // (one layer: the picture and its key together)
}
static void ov_c3_wheel_red(VkCommandBuffer cb, const ov_theme *t, int wi, float x, float y, float d, float alpha) {   // (c3rosso1) the user: out of the corner of the eye the cross's blink looked like the other keys: the lit key in red, at 1712, 2452 of the skin's sheets
    if (!ov_c3_redcap(cb, t, x, y, d, alpha)) ov_c3_wheel_key(cb, t, wi, -1, 1, 1.f, x, y, d, alpha);
}
static int ov_c3_arrows_draw(VkCommandBuffer cb, const ov_theme *t) {   // (c3frecce) the bow held, in the cross or on its own key: the four kinds of arrow in their colours round it, those there are none of grey; the lit key: the one the finger points at, before that the one on the bow. 1: drawn
    int dm_c3_arrows(int *sel, float *x, float *y) __attribute__((weak)), dm_c3_arrow_mask(void) __attribute__((weak)), dm_c3_arrow_kind(const char *nm) __attribute__((weak)); int asel = -1; float cx, cy;
    if (!dm_c3_arrows || !dm_c3_arrows(&asel, &cx, &cy)) return 0; const ov_ctl *L = OV_LAYOUTS[t->layout]; int wi = -1; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_C3_BTN_WHEEL) { wi = i; break; }   // (c3frecce3) the cross's key only for its look: with the cross off too (ov_c3_wheel_ctl has none then, and nothing was drawn)
    if (wi < 0) return 0;
    static const char *const AN[4] = {"StickyArrow", "ElectricArrow", "ExplosiveArrow", "AirBurstArrow"}; int am = dm_c3_arrow_mask ? dm_c3_arrow_mask() : -1; char an[48] = ""; if (dm_c3_ammo_name) dm_c3_ammo_name(an, sizeof an);
    int cur = dm_c3_arrow_kind ? dm_c3_arrow_kind(an) : -1; float H = (float)g_sext.height, R = OV_C3_ARR_R * H, D = OV_C3_ARR_D * H;
    for (int i = 0; i < 4; i++) {
        float a = ov_c3_wheel_angle(i, 4), x = cx + cosf(a) * R, y = cy + sinf(a) * R; int none = am >= 0 && !(am >> i & 1), lit = !none && i == (asel >= 0 ? asel : cur); float d = D * (lit && asel >= 0 ? 1.20f : 1.f);
        ov_c3_wheel_key(cb, t, wi, -1, lit, 1.f, x, y, d, none ? 0.6f : 1.f);
        ov_c3_arrowtex(cb, AN[i], 1, none, x, y, d * 0.66f, none ? 0.6f : 1.f);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);   // (the theme's texture again)
    }
    return 1;
}
static void ov_c3_arrow_dots(VkCommandBuffer cb, const ov_theme *t, float op) {   // (c3pallini1) the user: with the quick choice of the arrows on, a dot in the kind's colour on each side of the bow's own key, on its edge (c3pallini2), the side its picture opens at; the one on the bow ringed, a kind finished an empty grey ring
    int dm_c3_arrow_dots(int *cur) __attribute__((weak)), dm_c3_arrow_on(void) __attribute__((weak)); int cur = -1; if (g_c3_drawedit || t->layout != 1 || t->w != 2048 || t->h < 3272 || !dm_c3_arrow_dots || !dm_c3_arrow_on || !dm_c3_arrow_on()) return;
    int m = dm_c3_arrow_dots(&cur); if (m < 0) return; const ov_ctl *L = OV_LAYOUTS[t->layout]; int c = -1; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_DOWN && !strcmp(L[i].name, "dpad_down")) { c = i; break; }
    if (c < 0 || ov_off(&L[c])) return; float b[4]; ov_box(&L[c], (float)g_sext.width, (float)g_sext.height, b); float d = fminf(b[2], b[3]) * 0.29f;
    for (int i = 0; i < 4; i++) {
        float a = ov_c3_wheel_angle(i, 4); int none = !(m >> i & 1);
        ov_tsprite q = {c, -1, OVT_IDLE, 1040 + 32 * (none ? 8 : i == cur ? 4 + i : i), 3240, 32, 32, 0, 0}; q.ox = q.oy = -16.f / t->scale; ov_tsp(cb, t, &q, b[0] + cosf(a) * b[2], b[1] + sinf(a) * b[3], d * t->scale / 32.f, fminf(1.f, op + 0.35f));
    }
}
static void ov_c3_wheel_draw(VkCommandBuffer cb, const ov_theme *t, float op) {   // (the theme's texture bound)
    if (!dm_c3_wheel || dm_c3_ctx_mask() != ~0u) return;
    int arr = ov_c3_arrows_draw(cb, t); if (!arr) ov_c3_arrow_dots(cb, t, op);
    ov_c3_zl_hints(cb, t);
    ov_c3_zr_hint(cb, t);
    {   // (c3gren1) X throws the grenade with a double tap (the grenade key gone): the grenade key's icon, small, at X's top right corner
        int dm_c3_gren_x(void) __attribute__((weak)); int xi = dm_c3_gren_x ? dm_c3_gren_x() : -1;
        if (xi >= 0 && !ov_off(&OV_LAYOUTS[t->layout][xi])) { const ov_ctl *Lg = OV_LAYOUTS[t->layout]; int gi = -1;
            for (int i = 0; i < OV_N; i++) if (Lg[i].kind == OV_BUTTON && Lg[i].btn == DM_C3_BTN_GRENADE) { gi = i; break; }
            if (gi >= 0) { float Wg = (float)g_sext.width, Hg = (float)g_sext.height, bx[4]; ov_box(&Lg[xi], Wg, Hg, bx);
                float d = fmaxf(bx[2], bx[3]) * 0.86f; ov_c3_wheel_look(cb, t, gi, 0, 1, bx[0] + bx[2] * 0.80f, bx[1] - bx[3] * 0.80f, d, fminf(1.f, op + 0.3f)); } }   // (c3armi2) on the corner: beside the arrows it looked like a swap with the grenade
    }
    { int dm_c3_cross_off(void) __attribute__((weak)); if (dm_c3_cross_off && dm_c3_cross_off()) return; }   // (c3cross3) the user: the cross off still opened
    const ov_ctl *L = OV_LAYOUTS[t->layout], *wc = ov_c3_wheel_ctl(L); if (!wc) return;
    int sel = -1, last = -1, open = dm_c3_wheel(&sel, &last), ci[OV_C3_WHEEL_N], n = ov_c3_wheel_list(ci);   // (patch-c3wsel1) last: a control
    { int dm_c3_wheel_show(void) __attribute__((weak)); if (open && dm_c3_wheel_show && !dm_c3_wheel_show()) open = 0; }   // (patch-c3swipe1) a quick swipe: the wheel stays shut on screen
    const ov_tsprite *bg = NULL, *ring = NULL; for (int j = 0; j < t->n; j++) { if (t->sp[j].ctl == OV_N + 11) bg = &t->sp[j]; else if (t->sp[j].ctl == OV_N + 12) ring = &t->sp[j]; }
    float W = (float)g_sext.width, H = (float)g_sext.height;
    // (c3croce1) a cross, after Crysis 2's powers: the actions always shown, small and coloured round the wheel's button; the finger down, they spread out and grow
    // in 0.12 s (no dark disc), the one the finger points at bigger and ringed; DM_C3_CROSS=0: the old wheel (a disc, only the chosen one lit, the last action at the corner)
    int cross = dm_c3_act ? dm_c3_act() == 0 : 1;   // (c3menu1: the menu's Actions row, live)
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    float pz = 0.5f - 0.5f * cosf((float)(fmod(tt, 1.2) / 1.2 * 6.283185307));   // the asked one's pulse, 0 → 1 → 0 every 1.2 s
    uint32_t dm_c3_hint_mask(void); uint32_t hm = dm_c3_hint_mask();
    if (cross) {
        static double t_open; static int was_open; if (open && !was_open) t_open = tt; was_open = open;
        float k = open ? fminf(1.f, (float)((tt - t_open) / 0.12)) : 0.f; k = k * (2.f - k);   // eased out
        float b[4]; ov_box(wc, W, H, b); int wi = (int)(wc - L); float half = fmaxf(b[2], b[3]), K = 2.f * half, D0 = 0.62f * half, R0 = 1.50f * half, D1 = 0.86f * K, R1 = 1.16f * K, y0 = 0, h = H, bh; if (ov_band(W, H, &y0, &bh)) h = bh;
        float m = R1 + 0.55f * D1, gx = fminf(fmaxf(b[0], m), W - m), gy = fminf(fmaxf(b[1], y0 + m), y0 + h - m);   // open, all of it on the screen
        float cx = b[0] + (gx - b[0]) * k, cy = b[1] + (gy - b[1]) * k, R = R0 + (R1 - R0) * k, D = D0 + (D1 - D0) * k, al = open ? 1.f : fminf(1.f, op + 0.3f); int anyask = 0;
        if (arr) { int dm_c3_arrows(int *sel, float *x, float *y) __attribute__((weak)); int as; float ax = cx, ay = cy; if (dm_c3_arrows && dm_c3_arrows(&as, &ax, &ay) && open) { cx = ax; cy = ay; } }   // (c3frecce4) near an edge the arrows stand a little further in: their middle key with them
        for (int i = 0; i < n; i++) {
            if (ci[i] < 0 || arr) continue;   // (c3frecce4) the arrows are in their places
            float a = ov_c3_wheel_angle(i, n), x = cx + cosf(a) * R, y = cy + sinf(a) * R; int s2 = open && i == sel, askd = !s2 && (ov_c3_wheel_ask(L[ci[i]].btn) & hm);
            if (askd) anyask = 1;
            float d = D * (s2 ? 1.12f : askd ? 1.f + (open ? 0.12f : 0.60f) * pz : 1.f);
            if (askd) ov_c3_wheel_red(cb, t, wi, x, y, d * (open ? 1.f : 1.20f), 0.3f + 0.7f * pz);   // (c3wheelask3) the asked one beats: bigger, on the lit key
            ov_c3_wheel_key(cb, t, wi, ci[i], s2, askd ? 0.f : k, x, y, d, askd ? 1.f : al);
        }
        // the user: nothing moved in the key when it is touched: the ring grows and its four dots spread out, and come back as the finger goes (0.14 s at least, a quick tap shows it too)
        static float pa; static double pt, pd; int pr = wi >= 0 && dm_overlay_pressed(wi, 0) != 0; if (pr) pd = tt; float dt = (float)fmin(fmax(tt - pt, 0), 0.05); pt = tt; pa += ((pr || tt - pd < 0.14 ? 1.f : 0.f) - pa) * (1.f - expf(-dt / 0.045f));
        ov_c3_wheel_key(cb, t, wi, -1, 0, 1.f, cx, cy, K, al);
        if (anyask && !open) ov_c3_wheel_red(cb, t, wi, cx, cy, K, 0.1f + 0.9f * pz);   // the wheel's own key beats with the asked action's picture
        {   // (c3anello1) the user: always the wheel's own picture in the middle, never the last action (a quick tap still does that one again): lit for an asked action it showed another one
            const ov_tsprite *ic = NULL; int q = 0; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == wi && t->sp[j].state == OVT_IDLE && q++ == 1) ic = &t->sp[j];
            if (ic && ov_c3_nano() && t->layout == 1 && t->w == 2048 && t->h >= 3060) {   // its parts in the sheet (devtools/c3_cross_icon.py), in units of its 140 cell
                float u = K * 0.76f / 140.f, dist = (41.f + 17.f * pa) * u, dd = 40.f * u * (1.f + 0.20f * pa); ov_tsprite m = {wi, -1, OVT_IDLE, 1656, 2888, 140, 140, 0, 0}; m.ox = m.oy = -70.f / t->scale;
                ov_c3_wheel_disc(cb, t, &m, cx, cy, 140.f * u * (1.f + 0.10f * pa), al); ov_tsprite o = {wi, -1, OVT_IDLE, 1864, 2648, 40, 40, 0, 0}; o.ox = o.oy = -20.f / t->scale;
                for (int i = 0; i < 4; i++) ov_c3_wheel_disc(cb, t, &o, cx + (i == 1 ? dist : i == 3 ? -dist : 0), cy + (i == 0 ? -dist : i == 2 ? dist : 0), dd, al);
            } else if (ic) { ov_c3_wheel_disc(cb, t, ic, cx, cy, K * 0.76f, al);
                if (!ov_c3_nano()) { g_wdot.on = 1; g_wdot.x = cx; g_wdot.y = cy; g_wdot.d = K * 0.76f; g_wdot.a = al; for (int i = 0; i < 4; i++) g_wdot.sp[i] = i < n && ci[i] >= 0 ? ov_c3_wheel_col(L[ci[i]].name) : SP_GREY; } }
        }
        return;
    }
    if (!open) {   // the last action, small, at the button's lower right corner, on a bit of the dark disc
        int in = 0; for (int i = 0; i < n; i++) if (ci[i] >= 0 && ci[i] == last) in = 1;
        if (last < 0 || last >= OV_N || !in) return;
        float b[4]; ov_box(wc, W, H, b); float r = fminf(b[2], b[3]), x = b[0] + r * 0.70f, y = b[1] + r * 0.70f;
        ov_c3_wheel_disc(cb, t, bg, x, y, r * 0.95f, fminf(1.f, op + 0.25f));
        ov_c3_wheel_look(cb, t, last, 0, 1, x, y, r * 0.95f, fminf(1.f, op + 0.3f));
        return;
    }
    float g[4]; ov_c3_wheel_geom(wc, W, H, g);
    ov_c3_wheel_disc(cb, t, bg, g[0], g[1], 2 * ov_c3_wheel_outer(g), 0.93f);
    for (int i = 0; i < n; i++) {   // (patch-c3wsel1) the player's controls, clockwise from the top (wsel2: 6 places, an empty one shows nothing)
        if (ci[i] < 0) continue;
        float a = ov_c3_wheel_angle(i, n), x = g[0] + cosf(a) * g[2], y = g[1] + sinf(a) * g[2]; int s = i == sel;
        uint32_t ask = ov_c3_wheel_ask(L[ci[i]].btn);   // (a Switch button the game asks for; not the action buttons' own bits)
        if (s) ov_c3_wheel_disc(cb, t, ring, x, y, g[3] * 1.55f, 1.f);
        else if (ask & hm) ov_c3_wheel_disc(cb, t, ring, x, y, g[3] * 1.4f, 0.25f + 0.75f * pz);
        ov_c3_wheel_look(cb, t, ci[i], s, 0, x, y, g[3] * (s ? 1.2f : 1.f), s ? 1.f : 0.8f);
    }
    g_c3w_open = 1; g_c3w_sel = sel; for (int k = 0; k < 4; k++) g_c3w_g[k] = g[k];
}
// nx2arm-c3 (c3freccia1): the grab / silent-kill pop-up (dm_c3_grab_state): two chevrons beat towards it from the side of the view, so the swipe over it shows (DM_C3_SWIPE_ARROWS=0: none)
// (patch-c3hud1/3) our own HUD, shaped like the game's top bars: two curved segmented bars, health on the left and suit energy on the right, flat at their inner tip near the
// centre and rising to the outer ends; under the centre the ammo (clip / reserve), the fire mode as 1 or 3 bullets, the bow's arrow kind as a soft colour bar + a ring round the
// crosshair. Colours have a soft glow. DM_C3_HUD=0 off, DM_C3_HUD_Y (0..1 of the height, the arcs' top, default 0.025), DM_C3_HUD_AMMO=0 / DM_C3_HUD_RING=0 off.
int dm_c3_ammo(int *clip, int *size, int *reserve, int *weapon) __attribute__((weak));   // (patch-c3ammo2) loader.c: what the game's ammo element shows
void dm_c3_ammo_name(char *out, int n) __attribute__((weak));   // (patch-c3ammo5) loader.c: the ammo element's "<ammo>_<mode>" text
static int ov_c3_ammo_col(const char *nm) {   // the arrow's kind as a colour: normal green, explosive red, electric cyan, air burst orange (-1: not an arrow)
    if (strstr(nm, "ExplosiveArrow")) return SP_RED; if (strstr(nm, "ElectricArrow")) return SP_ACCENT; if (strstr(nm, "AirBurstArrow")) return SP_ORANGE;   /* (c3arancio1) the user: orange (violet before) */ if (strstr(nm, "Arrow")) return SP_GREEN; return -1;
}
static int ov_c3_ammo_bullets(const char *nm) {   // the fire mode as bullets: single 1, burst / auto 3, else 0 (the bow, C4, grenades, rockets: none)
    // (c3raffica1) the user: none for the Jackal (an automatic shotgun): the modes that are not named Single / Rapid too (FullAutoShotgun, Shotgun, Sniper, Gauss, KVolt, a mounted gun's Rapid_Mounted)
    if (strstr(nm, "Arrow") || strstr(nm, "Plant") || strstr(nm, "renade") || strstr(nm, "rocket") || strstr(nm, "missile")) return 0; const char *u = strchr(nm, '_'); if (!u) return 0;
    if (strstr(u, "FullAuto") || strstr(u, "Rapid") || strstr(u, "Auto") || strstr(u, "Burst") || strstr(u, "KVolt")) return 3;
    return strstr(u, "Single") || strstr(u, "Shotgun") || strstr(u, "Sniper") || strstr(u, "Gauss") ? 1 : 0;
}
static void ov_c3_glow(VkCommandBuffer cb, int c, float x0, float y0, float x1, float y1, float a, float g) {   // a block with a soft halo (two wider, fainter layers)
    ov_block(cb, c, x0 - 2 * g, y0 - 2 * g, x1 + 2 * g, y1 + 2 * g, a * 0.14f); ov_block(cb, c, x0 - g, y0 - g, x1 + g, y1 + g, a * 0.28f); ov_block(cb, c, x0, y0, x1, y1, a);
}
static void ov_c3_arc_curved(VkCommandBuffer cb, int s, float cx, float W, float H, float ytop, float frac, int c, int lit_all) {   // s -1 left, +1 right; segment 0 at the inner tip
    // (patch-c3hud5, back with c3arco1: the user liked it more than the one with the menu's cut corners) a dark, thin-edged curved band with many narrow ticks, the lit ones in the colour, a pointed end at the inner tip
    enum { NS = 44 }; float x_in = 0.05f * W, x_out = 0.25f * W, drop = H * 0.085f, th = H * 0.016f, pad = H * 0.006f, g = H * 0.0018f, ln = fmaxf(1.5f, H * 0.0014f), py = 0, px = 0;
    for (int pass = 0; pass < 2; pass++) {
        py = 0; px = 0;
        for (int k = 0; k <= NS; k++) {
            float t = (float)k / NS, x = cx + s * (x_in + t * (x_out - x_in)), y = ytop + drop * (1.f - t * t);
            if (k > 0) {
                float x0 = fminf(px, x), x1 = fmaxf(px, x), y0 = fminf(py, y), y1 = fmaxf(py, y) + th, w = x1 - x0;
                if (pass == 0) {   // the band behind and its two thin edges
                    ov_block(cb, SP_BLACK, x0, y0 - pad, x1, y1 + pad, 0.38f);
                    ov_block(cb, SP_MINT, x0, y0 - pad - ln, x1, y0 - pad, 0.55f); ov_block(cb, SP_MINT, x0, y1 + pad, x1, y1 + pad + ln, 0.55f);
                } else {   // the ticks
                    int lit = lit_all || (float)(k - 1) < frac * NS; float cxk = (x0 + x1) / 2, hw = w * 0.30f;
                    if (lit) ov_c3_glow(cb, c, cxk - hw, y0, cxk + hw, y1, 0.92f, g); else ov_block(cb, SP_MINT, cxk - hw, y0, cxk + hw, y1, 0.16f);
                }
            }
            px = x; py = y;
        }
    }
    {   // the pointed end at the inner tip: a short, thin wedge of two steps toward the centre
        float xt = cx + s * x_in, yt = ytop + drop;
        ov_block(cb, SP_MINT, xt - (s > 0 ? 0.0f : H * 0.018f), yt - pad, xt + (s > 0 ? H * 0.018f : 0.0f), yt - pad + ln, 0.55f);
        ov_block(cb, SP_MINT, xt - (s > 0 ? 0.0f : H * 0.012f), yt - pad + ln, xt + (s > 0 ? H * 0.012f : 0.0f), yt + th * 0.6f, 0.30f);
        ov_block(cb, SP_MINT, xt - (s > 0 ? 0.0f : H * 0.006f), yt + th * 0.6f, xt + (s > 0 ? H * 0.006f : 0.0f), yt + th + pad + ln, 0.30f);
    }
}
static void ov_c3_bar(VkCommandBuffer cb, int s, float cx, float W, float H, float ytop, float frac, int c) {   // s -1 left, +1 right; tick 0 at the inner end
    // (c3dritte1) the user: the Bars as the Arcs, only straight: the dark band with its two thin edges and the narrow upright ticks with their soft light (slanted ticks in a frame with cut corners
    // before). Whole pixels: every tick and every gap the same. Nearly gone (c red): as the tab, the ground turns red and beats, the ticks stay pale
    float th = H * 0.016f, pad = H * 0.006f, g = H * 0.0018f, ln = fmaxf(1.5f, H * 0.0014f), st = fmaxf(4.f, roundf(H * 0.0101f)), tw = fmaxf(2.f, roundf(st * 0.62f)), x_in = roundf(0.045f * W); int n = (int)((0.19f * W - 0.045f * W) / st);
    float xi = roundf(cx) + s * x_in, x0 = s > 0 ? xi : xi - n * st, x1 = x0 + n * st, y0 = roundf(ytop), y1 = y0 + roundf(th); int low = c == SP_RED;
    ov_block(cb, SP_BLACK, x0, y0 - pad, x1, y1 + pad, 0.38f);
    if (low) { struct timespec tb; clock_gettime(CLOCK_MONOTONIC, &tb); float beat = 0.2f + 0.8f * (0.5f + 0.5f * cosf((float)(fmod((double)tb.tv_sec + tb.tv_nsec / 1e9, 0.8) / 0.8 * 6.2831853f))); ov_block(cb, SP_RED, x0, y0 - pad, x1, y1 + pad, 0.75f * beat); c = SP_PALE; }
    ov_block(cb, SP_MINT, x0, y0 - pad - ln, x1, y0 - pad, 0.55f); ov_block(cb, SP_MINT, x0, y1 + pad, x1, y1 + pad + ln, 0.55f);
    float o = roundf((st - tw) / 2);
    for (int k = 0; k < n; k++) { float f = fminf(1.f, fmaxf(0.f, frac * n - k)), l = s > 0 ? x0 + k * st + o : x1 - (k + 1) * st + o;   // the last lit one fades with what is left of it
        if (f < 1.f) ov_block(cb, SP_MINT, l, y0, l + tw, y1, 0.16f * (1.f - f));
        if (f > 0.f) ov_c3_glow(cb, c, l, y0, l + tw, y1, 0.92f * f, g); }
}
static void ov_c3_arc(VkCommandBuffer cb, int s, float cx, float W, float H, float ytop, float frac, int c, int lit_all) {   // s -1 left, +1 right; tick 0 at the inner end
    if (dm_c3_hstyle && dm_c3_hstyle() != 0) ov_c3_arc_curved(cb, s, cx, W, H, ytop, frac, c, lit_all);   // (c3arco1) Arcs
    else ov_c3_bar(cb, s, cx, W, H, ytop, lit_all ? 1.f : frac, c);   // Bars
}
static void ov_c3_line(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float lw, float a) {   // a thin line of small blocks (c3tab1)
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy); int n = (int)(len / (lw * 0.5f)) + 1;
    for (int k = 0; k <= n; k++) { float t = (float)k / n, x = x0 + dx * t, y = y0 + dy * t; ov_block(cb, sp, x - lw / 2, y - lw / 2, x + lw / 2, y + lw / 2, a); }
}
static int ov_c3_hextex(VkCommandBuffer cb, float x, float y, float R, int pressed, float a, char L) {   // the Nanosuit look's hexagon as a ready picture (devtools/c3_weapon_hexagons.py: the same as beside the weapon); the procedural texture bound before and after. 0: a sheet without it
    const ov_theme *t = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; static const char AB[] = "ABXY"; const char *k = strchr(AB, L); if (!t || t->layout != 1 || t->w != 2048 || t->h < 3060 || !L || !k) return 0;
    ov_tsprite m = {0, -1, OVT_IDLE, 612.f + 152.f * (float)(k - AB), 2884, 150, 150, 0, 0}; m.ox = m.oy = -75.f / t->scale; float kk = R * (pressed ? 1.06f : 1.f) / 70.f * t->scale;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL);
    ov_tsp(cb, t, &m, x, y, kk, pressed ? 1.f : 0.5f + 0.5f * a); if (pressed) { m.u = 612.f + 152.f * 4; ov_tsp(cb, t, &m, x, y, kk, 1.f); }
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); return 1;
}
static void ov_c3_hexkey(VkCommandBuffer cb, float x, float y, float R, int col, int pressed, float a, char L) {   // (c3wmhex1) a flat-topped hexagon key: dark, a veil and an edge in col, its letter (c3wmhex3: drawn here in white strokes; the theme's pad there carries icons, not letters)
    if (dm_c3_icostyle && dm_c3_icostyle() == 1 && col != SP_MINT && ov_c3_hextex(cb, x, y, R, pressed, a, L)) return;
    float lw = fmaxf(2.0f, R * 0.09f);
    if (dm_c3_icostyle && dm_c3_icostyle() == 1 && col != SP_MINT) {   // (c3esa1) Nanosuit, weapon menu: a flat-topped hexagon as the game's, dark, its tone, a green edge
        int tone = col == SP_RED ? SP_HXA : col == SP_VIOLET ? SP_HXB : col == SP_BLUE ? SP_HXX : SP_HXY;
        float H = R * 0.866f;
        for (float dy = -H; dy < H; dy += 1.0f) { float hw = R - 0.5f * R * fminf(1.f, fabsf(dy + 0.5f) / H);
            ov_block(cb, SP_BLACK, x - hw, y + dy, x + hw, y + dy + 1.0f, 0.82f * a); ov_block(cb, tone, x - hw, y + dy, x + hw, y + dy + 1.0f, (pressed ? 0.90f : 0.55f) * a); }
        const float p[6][2] = {{-R, 0}, {-R / 2, -H}, {R / 2, -H}, {R, 0}, {R / 2, H}, {-R / 2, H}};
        for (int k = 0; k < 6; k++) { const float *u = p[k], *v = p[(k + 1) % 6]; ov_c3_line(cb, SP_MINT, x + u[0], y + u[1], x + v[0], y + v[1], lw * 0.7f, a); }
    } else if (dm_c3_icostyle && dm_c3_icostyle() == 1) {   // (c3nano4) the Nanosuit look: a square with its top right and bottom left corners cut, in the same colour
        float q = R * 0.86f, cut = q * 0.37f;
        for (float dy = -q; dy < q; dy += 1.0f) { float x0 = x - q + fmaxf(0, dy + 0.5f - (q - cut)), x1 = x + q - fmaxf(0, -q + cut - dy - 0.5f);
            ov_block(cb, SP_BLACK, x0, y + dy, x1, y + dy + 1.0f, 0.62f * a); ov_block(cb, col, x0, y + dy, x1, y + dy + 1.0f, (pressed ? 0.55f : 0.26f) * a); }
        const float p[6][2] = {{-q, -q}, {q - cut, -q}, {q, -q + cut}, {q, q}, {-q + cut, q}, {-q, q - cut}};
        for (int k = 0; k < 6; k++) { const float *u = p[k], *v = p[(k + 1) % 6]; ov_c3_line(cb, col, x + u[0], y + u[1], x + v[0], y + v[1], lw * 0.7f, a); }
    } else {   // (c3colmenu1) the Colour look: a rounded square, as its keys of play (a hexagon before)
        float q = R * 0.86f, cr = q * 0.30f, u = q - cr;
        for (float dy = -q; dy < q; dy += 1.0f) { float o = fmaxf(0.f, fabsf(dy + 0.5f) - u), hw = u + sqrtf(fmaxf(0.f, cr * cr - o * o));
            ov_block(cb, SP_BLACK, x - hw, y + dy, x + hw, y + dy + 1.0f, 0.62f * a); ov_block(cb, col, x - hw, y + dy, x + hw, y + dy + 1.0f, (pressed ? 0.55f : 0.26f) * a); }
        for (int k = 0; k < 4; k++) { static const float sx[4] = {1, -1, -1, 1}, sy[4] = {1, 1, -1, -1}; float px = 0, py = 0;
            for (int t = 0; t <= 5; t++) { float an = (k * 90.f + t * 18.f) * 0.0174533f, qx = x + sx[k] * u + cr * cosf(an), qy = y + sy[k] * u + cr * sinf(an); if (t) ov_c3_line(cb, col, px, py, qx, qy, lw * 0.7f, a); px = qx; py = qy; }
            int n = (k + 1) & 3; float an = (k + 1) * 90.f * 0.0174533f; ov_c3_line(cb, col, px, py, x + sx[n] * u + cr * cosf(an), y + sy[n] * u + cr * sinf(an), lw * 0.7f, a); }
    }
    float h = R * 0.40f, w = h * 0.72f, sw = fmaxf(2.0f, R * 0.11f), wa = fminf(1.f, a * 1.4f);
    #define LN(x0, y0, x1, y1) ov_c3_line(cb, SP_WHITE, x + (x0), y + (y0), x + (x1), y + (y1), sw, wa)
    if (L == 'X') { LN(-w, -h, w, h); LN(w, -h, -w, h); }
    else if (L == 'Y') { LN(-w, -h, 0, 0); LN(w, -h, 0, 0); LN(0, 0, 0, h); }
    else if (L == 'A') { LN(-w, h, 0, -h); LN(0, -h, w, h); LN(-w * 0.5f, h * 0.25f, w * 0.5f, h * 0.25f); }
    else if (L == 'B') { LN(-w, -h, -w, h); LN(-w, -h, w * 0.45f, -h); LN(w * 0.45f, -h, w * 0.8f, -h * 0.65f); LN(w * 0.8f, -h * 0.65f, w * 0.8f, -h * 0.3f); LN(w * 0.8f, -h * 0.3f, w * 0.45f, 0); LN(w * 0.45f, 0, -w, 0);
                         LN(w * 0.45f, 0, w, h * 0.35f); LN(w, h * 0.35f, w, h * 0.65f); LN(w, h * 0.65f, w * 0.55f, h); LN(w * 0.55f, h, -w, h); }
    #undef LN
}
static void ov_c3_rrect(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float cr, float a) {   // (c3jcs11) a filled rounded rectangle: the middle as one block, the round ends row by row
    if (y1 - y0 > 2.f * cr + 0.5f) ov_block(cb, sp, x0, y0 + cr, x1, y1 - cr, a);
    for (float d = 0; d < cr; d += 1.0f) { float dy = cr - d - 0.5f, in = cr - sqrtf(fmaxf(0.f, cr * cr - dy * dy));
        float e = fminf(d + 1.0f, cr);   // (the last row stops at the middle: over the other half's it showed as a line across a see-through disc)
        ov_block(cb, sp, x0 + in, y0 + d, x1 - in, y0 + e, a); ov_block(cb, sp, x0 + in, y1 - e, x1 - in, y1 - d, a); }
}
static void ov_c3_tab_edge(VkCommandBuffer cb, int sp, float x0, float x1, float h, float c, int round, float lw, float a) {   // (c3scheda1) the tab's outline, open at the top: its two lower corners cut, or round
    ov_c3_line(cb, sp, x0, 0, x0, h - c, lw, a); ov_c3_line(cb, sp, x1, 0, x1, h - c, lw, a); ov_c3_line(cb, sp, x0 + c, h, x1 - c, h, lw, a);
    if (!round) { ov_c3_line(cb, sp, x0, h - c, x0 + c, h, lw, a); ov_c3_line(cb, sp, x1, h - c, x1 - c, h, lw, a); return; }
    for (int k = 0; k < 8; k++) { float u = 1.5707963f * k / 8, v = 1.5707963f * (k + 1) / 8, cu = c * (1 - cosf(u)), su = h - c + c * sinf(u), cv = c * (1 - cosf(v)), sv = h - c + c * sinf(v);
        ov_c3_line(cb, sp, x0 + cu, su, x0 + cv, sv, lw, a); ov_c3_line(cb, sp, x1 - cu, su, x1 - cv, sv, lw, a); }
}
static void ov_c3_tab_fill(VkCommandBuffer cb, int sp, float x0, float x1, float h, float c, int round, float a) {   // its inside
    float y = floorf(h - c); ov_block(cb, sp, x0, 0, x1, y, a);
    for (; y < h; y += 1.0f) { float t = fminf(fmaxf(0.f, y + 0.5f - (h - c)), c), o = round ? c - sqrtf(fmaxf(0.f, c * c - t * t)) : t; ov_block(cb, sp, x0 + o, y, x1 - o, fminf(y + 1.0f, h), a); }
}
static void ov_c3_tab(VkCommandBuffer cb, float W, float H, float frac, int text, float glow) {   // glow 0..1: the frame blinks (c3tabask1)   // (c3tab1) the top centre tab: CRYSIS 3 with a mark when the suit's energy is full, else the energy bar; a tap opens the menu
    float r[4]; if (text < 0) ov_c3_tab_rect_open(W, H, r); else ov_c3_tab_look(W, H, r); float x0 = roundf(r[0]), x1 = roundf(r[0] + r[2]), h = roundf(r[3]), mid = ov_c3_tab_thin() == 2, cut = H * (text < 0 ? 0.020f : mid ? 0.0140f : 0.0095f), lw = fmaxf(2.0f, H * (text < 0 ? 0.0028f : 0.0020f)), cx = W * 0.5f;
    // (c3rossa1 / c3rossa2) the energy nearly gone: as in the game the bar's ground turns red (not its ticks), and it beats with the cloak's key (ov_c3_own_under: the same clock, 0.8 s)
    int low = !text && frac * 100 < DM_C3_EN_LOW; float beat = 1.f; if (low) { struct timespec tb; clock_gettime(CLOCK_MONOTONIC, &tb); beat = 0.2f + 0.8f * (0.5f + 0.5f * cosf((float)(fmod((double)tb.tv_sec + tb.tv_nsec / 1e9, 0.8) / 0.8 * 6.2831853f))); }
    // (c3scheda1) the user: the tab did not belong with the keys. The Colour look: as they are, their see-through dark ground, a thin light rim, round corners (nothing green); the Nanosuit look
    // keeps the green edge and the cut corners, which its keys have too. The hub's row open (text < 0) is drawn before this: no ground over its icons
    int rnd = !ov_c3_nano(); if (rnd) { cut = H * (text < 0 ? 0.024f : mid ? 0.0175f : 0.0125f); lw = fmaxf(1.5f, H * 0.0017f); }
    if (text >= 0) { ov_c3_tab_fill(cb, SP_CAP, x0, x1, h, cut, rnd, rnd ? 0.46f : 0.30f); if (low) ov_c3_tab_fill(cb, SP_RED, x0, x1, h, cut, rnd, 0.75f * beat); }
    if (rnd) {
        ov_c3_tab_edge(cb, SP_WHITE, x0, x1, h, cut, 1, lw, text >= 0 ? 0.17f : 0.30f); }
    else for (int ps = 0; ps < 2; ps++) { g_halo = ps ? 0 : fmaxf(1.5f, H * 0.0018f); ov_c3_tab_edge(cb, SP_MINT, x0, x1, h, cut, 0, lw, 0.90f); }   // (c3bordo1)
    if (glow > 0) {   // (c3tabask1) the game asks for + or −: the frame again, thicker and a little outside, fading in and out
        float lg = fmaxf(2.0f, H * 0.0028f), o = lg * 1.5f; ov_c3_tab_edge(cb, SP_RED, x0 - o, x1 + o, h + o, cut + (rnd ? o : 0), rnd, lg * 2.5f, glow); }
    if (text < 0) return;   // (c3tabrow1) the hub's row is drawn inside
    { static int tt = -1; if (tt < 0) { const char *e = getenv("DM_C3_TAB_TEXT"); tt = e && atoi(e) > 0; } if (!tt && text) { float aw = h * (mid ? 0.28f : 0.36f), ah = h * (mid ? 0.13f : 0.16f), ay = h * 0.46f, al = fmaxf(2.f, H * 0.0032f);   // (c3tab3) the user: a small mint chevron in the middle, pointing down (touch: the menu)
        for (int ps = 0; ps < 2; ps++) { g_halo = ps ? 0 : fmaxf(1.5f, H * 0.0018f); ov_c3_line(cb, SP_MINT, cx - aw, ay - ah, cx, ay + ah, al, 0.95f); ov_c3_line(cb, SP_MINT, cx, ay + ah, cx + aw, ay - ah, al, 0.95f); } return; } }   // (c3tab2: energy full, the tab stays empty; not full, the bar as before) the user: the tab empty (the mark and CRYSIS 3 looked copied from the Crysis 2 port); DM_C3_TAB_TEXT=1 brings them back
    if (text) {
        float lx = x0 + r[2] * 0.14f, ly = h * 0.5f, R = h * 0.30f;   // the mark: a hexagon with a chevron in it
        for (int k = 0; k < 6; k++) { float a0 = (60.f * k + 30.f) * 0.0174533f, a1 = (60.f * (k + 1) + 30.f) * 0.0174533f; ov_c3_line(cb, SP_MINT, lx + R * cosf(a0), ly + R * sinf(a0), lx + R * cosf(a1), ly + R * sinf(a1), lw, 0.95f); }
        ov_c3_line(cb, SP_MINT, lx - R * 0.42f, ly - R * 0.10f, lx, ly + R * 0.30f, lw, 0.95f); ov_c3_line(cb, SP_MINT, lx, ly + R * 0.30f, lx + R * 0.42f, ly - R * 0.10f, lw, 0.95f);
        if (g_ov.gl) {   // CRYSIS 3, letters spaced out
            const char *t = "CRYSIS 3"; float kk = H * 0.036f / (float)g_ov.gl, sp = H * 0.016f, tw = 0; char ch[2] = {0, 0};
            for (const char *q = t; *q; q++) { ch[0] = *q; tw += ov_fps_len(ch, kk) + (q[1] ? sp : 0); }
            float tx = cx + r[2] * 0.06f - tw / 2, ty = ly - (float)g_ov.gl * kk / 2;
            for (const char *q = t; *q; q++) { ch[0] = *q; ov_fps_text(cb, 0, ch, tx, ty, kk); tx += ov_fps_len(ch, kk) + sp; }
        }
    } else {
        // (c3tacche1) the user: as the game's own energy bar: straight, thin, close ticks, white with a little green, a dark edge under them; the last lit one fades with what is left
        // of it. Inside the frame, its cut corners followed row by row (the ticks between them in one piece)
        // (c3tacche2) the user: the gaps did not look right: 3 or 4 pixels in turn, some with a light hairline between two dark edges. Whole pixels now, every tick and every gap the same, on the tab's
        // dark ground
        float in0 = H * 0.0065f, ci = fmaxf(1.f, cut - in0 * 0.7f), yb = roundf(h - cut), ye = roundf(h - in0), av = x1 - x0 - 2 * in0, pt = fmaxf(3.f, roundf(H * (mid ? 0.0093f : 0.0074f))), gp = fmaxf(1.f, roundf(pt * (mid ? 0.30f : 0.37f))), f = frac < 0 ? 0 : frac > 1 ? 1 : frac;
        int nt = (int)((av + gp) / pt); float xs = roundf(x0 + in0 + (av - (nt * pt - gp)) / 2), yt = roundf(in0);
        for (int k = 0; k < nt; k++) {
            float v = fminf(1.f, fmaxf(0.f, f * nt - k)), l = xs + k * pt, q = l + pt - gp, al = 0.12f + 0.68f * v; int sp = SP_PALE;
            float cw = rnd ? ci : ye - yb; int side = l < x0 + in0 + cw || q > x1 - in0 - cw;
            ov_block(cb, sp, l, yt, q, side ? yb : ye, al);
            if (side) for (float y = yb; y < ye; y += 1.0f) { float t = fminf(y + 0.5f - yb, ci), o = in0 + (rnd ? ci - sqrtf(fmaxf(0.f, ci * ci - t * t)) : y - yb), m = fmaxf(l, x0 + o), n = fminf(q, x1 - o); if (n > m) ov_block(cb, sp, m, y, n, fminf(y + 1.0f, ye), al); } }
    }
}
static void ov_c3_ebar(VkCommandBuffer cb, float W, float H, float frac, int c) {   // (c3hudbar3) the suit's energy beside the gear, in the theme icons' mint:
    // one bar in two halves either side of the gear, filling left to right; its segments touch (a hairline between them), the empty ones dim
    (void)c; float cx = W * 0.5f, yc = H * 0.057f, th = H * 0.030f, half = H * 0.213f, gap = H * (ov_c3_pill_on() ? 0.062f : 0.051f), hl = fmaxf(1.0f, H * 0.0012f); enum { N = 13 };
    float step = half / N;
    for (int k = 0; k < 2 * N; k++) {
        float x = k < N ? cx - gap - half + k * step : cx + gap + (k - N) * step;
        int lit = (float)k < frac * 2 * N;
        ov_block(cb, SP_MINT, x, yc - th / 2, x + step - hl, yc + th / 2, lit ? 0.60f : 0.15f);   // (c3hudbar4) see-through, as the theme icons
    }
}
static float ov_c3_seg(VkCommandBuffer cb, int sp, float x, float y, float h, const char *t, int draw) {   // (c3giro8) digits as a segment display (thin lines), top left at (x, y), h tall; returns the width
    static const uint8_t SG[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};   // a b c d e f g
    float w = h * 0.40f, gap = h * 0.10f, lw = fmaxf(1.5f, h * 0.075f), m = lw * 0.9f, hy = h / 2, cx = x;
    for (const char *q = t; *q; q++) {
        if (*q >= '0' && *q <= '9') { if (draw) { uint8_t g = SG[*q - '0'];
                if (g & 1) ov_c3_line(cb, sp, cx + m, y, cx + w - m, y, lw, 1.f);
                if (g & 2) ov_c3_line(cb, sp, cx + w, y + m, cx + w, y + hy - m, lw, 1.f);
                if (g & 4) ov_c3_line(cb, sp, cx + w, y + hy + m, cx + w, y + h - m, lw, 1.f);
                if (g & 8) ov_c3_line(cb, sp, cx + m, y + h, cx + w - m, y + h, lw, 1.f);
                if (g & 16) ov_c3_line(cb, sp, cx, y + hy + m, cx, y + h - m, lw, 1.f);
                if (g & 32) ov_c3_line(cb, sp, cx, y + m, cx, y + hy - m, lw, 1.f);
                if (g & 64) ov_c3_line(cb, sp, cx + m, y + hy, cx + w - m, y + hy, lw, 1.f); }
            cx += w + gap; }
        else if (*q == '/') { if (draw) ov_c3_line(cb, SP_GREY, cx + gap, y + h, cx + gap + w * 0.6f, y, lw, 1.f); cx += w * 0.6f + 3 * gap; }
        else cx += w * 0.5f;
    }
    return cx - x - gap;
}
static void ov_c3_hud(VkCommandBuffer cb) {
    static int py_set = 0; static float py = 0.025f; int on = dm_c3_hstyle ? dm_c3_hstyle() != 2 : 1;   // (c3menu1: the Centre HUD row, live)
    if (!py_set) { py_set = 1; const char *e = getenv("DM_C3_HUD_Y"); if (e && atof(e) > 0) py = (float)atof(e); }
    int dm_c3_hp(void); uint32_t dm_c3_ctx_mask(void);
    if (dm_c3_ctx_mask() != ~0u) return;   // (c3hudammo1) the user: Centre HUD off, ammo on: the ammo still shows (only the bars and the tab go)
    float W = (float)g_sext.width, H = (float)g_sext.height, cx = W * 0.5f, ytop = H * py, ytip = ytop + H * 0.085f + H * 0.020f;
    {   // (c3hudflat1) straight bars level with the gear (top centre), the ammo just under them
        int flat = dm_c3_hstyle ? dm_c3_hstyle() == 0 : 1, ys = getenv("DM_C3_HUD_Y") != NULL;   // (c3menu1: live)
        if (flat) { if (!ys) ytop = H * 0.049f; ytip = ytop + H * 0.016f + H * 0.020f; if (dm_c3_tab_on && dm_c3_tab_on()) { float lr[4]; ov_c3_tab_look(W, H, lr); ytip = lr[3] + H * 0.008f; } }   // (c3sottile1) the count goes up with the thin tab
    }
    int hp = dm_c3_hp(), en = dm_c3_energy ? dm_c3_energy() : -1, su = dm_c3_suit ? dm_c3_suit() : -1;
    static int hpon = -1; if (hpon < 0) { const char *e = getenv("DM_C3_HUD_HP"); hpon = e && atoi(e) != 0; }   // nx2arm-c3: the health bar is off unless DM_C3_HUD_HP=1
    if (on && (hpon || (dm_c3_top && (dm_c3_top() == 2 || dm_c3_top() == 3))) && hp >= 0) ov_c3_arc(cb, -1, cx, W, H, ytop, hp > 100 ? 1.f : hp / 100.f, hp > 50 ? SP_WHITE : hp > 25 ? SP_AMBER : SP_RED, 0);   // (c3coloribarre1) the user: too many colours: the health plain white, a colour only when it is low
    int fl2 = dm_c3_hstyle ? dm_c3_hstyle() == 0 : 1;   // (c3menu1: live)
    if (en < 0 && dm_c3_ctx_mask() == ~0u) en = 100;   // (c3giro1) not known yet (the game sends it at its first change): full, the tab shows at once
    if (on && dm_c3_tab_on && dm_c3_tab_on()) { if (en >= 0) {
        // (c3tabask1) + (the Crysis menu) and − (the suit's menu) live in the tab: its frame blinks as long as the game's message asks for them (c3cervello1: no tail of 8 s after it)
        uint32_t dm_c3_hint_mask(void); uint32_t hm = c3_hub_blink_on() ? dm_c3_hint_mask() & (DM_BTN_PLUS | DM_BTN_MINUS) : 0;
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t nowns = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; static uint32_t was;
        if (hm && !was) c3_blink_start_ok(nowns, hm); was = hm;
        float glow = 0; if (hm) { double tt = (double)nowns / 1e9; glow = 0.5f - 0.5f * cosf((float)(fmod(tt, 1.2) / 1.2 * 6.283185307));   // (c3menutasti1) red, at the other keys' pace
        if (glow < 0.02f) glow = 0; }
        { int dm_c3_hub(int *item) __attribute__((weak)); int it; if (dm_c3_hub && dm_c3_hub(&it) == 2) { ov_c3_tab(cb, W, H, 0, -1, glow); } else   // (c3tabrow1) the row open in the tab: the frame only, the icons over it
        ov_c3_tab(cb, W, H, en > 100 ? 1.f : en / 100.f, en >= 99 && su != 2, glow); } } }   // (c3tab1) the tab: CRYSIS 3 when full, else the bar
    else if (on && en >= 0 && dm_c3_top && (dm_c3_top() == 1 || dm_c3_top() == 2)) ov_c3_arc(cb, +1, cx, W, H, ytop, en > 100 ? 1.f : en / 100.f, en < DM_C3_EN_LOW ? SP_RED : SP_PALE, 0);   // (c3coloribarre1) the tab's own colour, whatever the suit does; red when nearly gone, as the tab   // (c3menu5) Bars: the energy alone, on the right, the health bar's twin
    else if (on && en >= 0 && fl2 && !hpon) ov_c3_ebar(cb, W, H, en > 100 ? 1.f : en / 100.f, su == 1 ? SP_AMBER : su == 2 ? SP_VIOLET : SP_WHITE);   // (c3hudbar1) the loading screen's bar round the gear
    else if (on && en >= 0) ov_c3_arc(cb, +1, cx, W, H, ytop, en > 100 ? 1.f : en / 100.f, en < DM_C3_EN_LOW ? SP_RED : SP_PALE, 0);   // (c3coloribarre1) the tab's own colour, whatever the suit does; red when nearly gone, as the tab
    {   // ammo under the centre, red when the clip is nearly empty
        int am = dm_c3_ammo_on ? dm_c3_ammo_on() : 1;   // (c3menu1: the Ammo row, live)
        int cl, sz, rs, wp;
        int dm_c3_hub(int *item) __attribute__((weak)); int hit, tabopen = ov_c3_hub_in_tab() && dm_c3_hub && dm_c3_hub(&hit) == 2;   // (c3tabrow4) the open tab covers the counter: not drawn over it
        if (am && !tabopen && g_ov.gl && dm_c3_ammo && dm_c3_ammo(&cl, &sz, &rs, &wp)) {
            static int seg = -1; if (seg < 0) { const char *e = getenv("DM_C3_HUD_SEG"); seg = !(e && !atoi(e)); }   // (c3giro8) segment digits; DM_C3_HUD_SEG=0: the counter's font and bullets as before
            char nm[48] = ""; if (dm_c3_ammo_name) dm_c3_ammo_name(nm, sizeof nm);
            int nb = ov_c3_ammo_bullets(nm), low = (sz > 0 && cl * 4 <= sz) || rs <= 0;
            { static char was[48]; if (strcmp(was, nm)) { snprintf(was, sizeof was, "%s", nm); VKLOG("[c3wpn] the weapon's ammo is now '%s'", nm); } }   // (c3menu3) to learn the names for the icons
            if (seg) {
                char a[16], b2[24]; float h = H * 0.036f, ty = ytip + H * 0.010f;
                if (sz > 0) { snprintf(a, sizeof a, "%d", cl); snprintf(b2, sizeof b2, " / %d", rs); } else { a[0] = 0; snprintf(b2, sizeof b2, "%d", rs); }
                float wa = ov_c3_seg(cb, 0, 0, 0, h, a, 0), wb = ov_c3_seg(cb, 0, 0, 0, h, b2, 0), x = cx - (wa + wb) / 2;
                int top = dm_c3_top ? dm_c3_top() : 0, bow = strstr(nm, "Arrow") ? 1 : strstr(nm, "Pistol") ? 2 : (strstr(nm, "grenade") || strstr(nm, "Grenade")) ? 3 : 0;   // (c3menu4: names from log 163747: HPistolBullet, SMGBullet, ScarBullet, explosivegrenade)   // (c3menu3) Bars: the weapon's icon and the counter left of the gear; Bars + health: under the health bar
                char wn[32] = ""; { void dm_c3_weapon_name(char *, int) __attribute__((weak)); if (dm_c3_weapon_name) dm_c3_weapon_name(wn, sizeof wn); } int wk = ov_c3_wkind(nm, wn), wt = ov_c3_weapontex(NULL, wk, 0, 0, 0), arcs = dm_c3_hstyle && dm_c3_hstyle() == 1; float ww = h * 2.7f;   // (c3armi1)
                { static char wasw[84]; char now[84]; snprintf(now, sizeof now, "%s / %s", wn, nm); if (strcmp(wasw, now)) { snprintf(wasw, sizeof wasw, "%s", now); static int nl; if (nl++ < 150) VKLOG("[c3arma] %s: picture %d, bullets %d", now, wk, nb); } }
                if (wt && !arcs && top != 1 && top != 2) x += ww / 2 + h * 0.1f;   // the weapon left of the count, the two centred together
                float ho = fmaxf(1.5f, H * 0.0020f), xs = x;   // (c3bordo1) the user: the counter was lost on a bright scene: everything of it twice, first black and a little wider
                for (int ps = 0; ps < 2; ps++) { g_halo = ps ? 0 : ho; x = xs;
                if (top == 1 || top == 2) {
                    float iw = h * 2.4f, ix;
                    if (top == 1) { x = cx - W * 0.045f - (ov_c3_pill_on() ? H * 0.030f : 0) - (wa + wb); ty = ytop + H * 0.008f - h * 0.5f; ix = x - iw - h * 0.3f; }
                    else { ix = cx - W * 0.19f; x = ix + iw + h * 0.3f; ty = ytop + H * 0.016f + H * 0.014f; }
                    if (bow == 1) { int ac = (sz > 0 ? cl : 0) + rs > 0 ? ov_c3_ammo_col(nm) : -1; float ax = ix + iw / 2, ay = ty + h / 2;   // (c3frecce1)
                        if (ov_c3_arrowtex(NULL, nm, 1, 0, 0, 0, 0, 0)) { if (ps) ov_c3_arrowtex(cb, nm, 1, ac < 0, ax, ay, h * 1.15f, ac == SP_GREEN ? 0.55f : 0.85f); } else if (!ps) { for (int q = 0; q < 4; q++) ov_c3_arrowpic(cb, SP_BLACK, nm, ax + (q & 1 ? ho : -ho), ay + (q & 2 ? ho : -ho), h * 0.72f, 0.5f); } else ov_c3_arrowpic(cb, ac >= 0 ? ac : SP_MINT, nm, ax, ay, h * 0.72f, 1.f); }
                    else if (wt) { if (ps) ov_c3_weapontex(cb, wk, ix + iw / 2, ty + h / 2, ww); }
                }
                else if (dm_c3_hstyle && dm_c3_hstyle() != 0) {   // (c3colpi2) the curved bars: the count lay over the game's objective line; up between the gear and that line, centred with its bullets between the bars' tips
                    ty = H * 0.088f; if (nb) x -= (h * 0.45f + (float)nb * H * 0.0125f) / 2.f; }
                float bcx = x + (wa + wb) / 2;
                if (wt && ps && top != 1 && top != 2) { if (arcs) ov_c3_weapontex(cb, wk, cx - W * 0.049f - (ov_c3_pill_on() ? H * 0.012f : 0), H * 0.066f, ww); else ov_c3_weapontex(cb, wk, x - ww / 2 - h * 0.2f, ty + h / 2, ww); }   // (c3armi1) the arcs: left of the gear, over the left arc's end (beside the count there is no room, under it is the game's objective)
                if (a[0]) ov_c3_seg(cb, low ? SP_RED : SP_MINT, x, ty, h, a, 1);
                ov_c3_seg(cb, !a[0] && low ? SP_RED : SP_MINT, x + wa + (a[0] ? h * 0.10f : 0), ty, h, b2, 1);
                float by = ty + h + H * 0.012f, lw = fmaxf(1.5f, h * 0.07f);
                { bcx = x + wa + wb + h * 0.45f + (float)nb * H * 0.0125f / 2.f; by = ty + h * 0.5f - H * 0.0106f; }   // (c3colpi1) the user: under the count the bullets lay over the game's writings: beside it, as the bow's arrow (the bars too)
                for (int k = 0; k < nb; k++) {   // (c3hudbullet1) the fire mode as the sheet's bullets (orange): a body, a pointed tip, a base line; 1 or 3
                    float bx = bcx + (k - (nb - 1) / 2.f) * H * 0.0125f, hw = H * 0.0042f, u = H * 0.0036f;
                    ov_block(cb, SP_AMBER, bx - hw, by + u * 2.4f, bx + hw, by + u * 5.2f, 1.f);   // the case
                    ov_block(cb, SP_AMBER, bx - hw * 0.8f, by + u * 1.2f, bx + hw * 0.8f, by + u * 2.4f, 1.f); ov_block(cb, SP_AMBER, bx - hw * 0.5f, by + u * 0.4f, bx + hw * 0.5f, by + u * 1.2f, 1.f);   // the tip
                    ov_block(cb, SP_AMBER, bx - hw, by + u * 5.5f, bx + hw, by + u * 5.9f, 1.f);   // the base
                }
                if (bow == 1 && top != 1 && top != 2) {   // (c3hudfreccia2/3) the user: the bow's count had nothing with it, the counter under the tab: the sheet's arrow beside it, in the arrow kind's colour
                    int ac = (sz > 0 ? cl : 0) + rs > 0 ? ov_c3_ammo_col(nm) : -1; float ax = x + wa + wb + h * 0.95f, ay = ty + h / 2;   // (c3frecce1) the kind's own picture
                    if (ov_c3_arrowtex(NULL, nm, 1, 0, 0, 0, 0, 0)) { if (ps) ov_c3_arrowtex(cb, nm, 1, ac < 0, ax, ay, h * 1.15f, ac == SP_GREEN ? 0.55f : 0.85f); } else if (!ps) { for (int q = 0; q < 4; q++) ov_c3_arrowpic(cb, SP_BLACK, nm, ax + (q & 1 ? ho : -ho), ay + (q & 2 ? ho : -ho), h * 0.72f, 0.5f); } else ov_c3_arrowpic(cb, ac >= 0 ? ac : SP_MINT, nm, ax, ay, h * 0.72f, 1.f); }
                }
            } else {
            char t[32]; if (sz > 0) snprintf(t, sizeof t, "%d / %d", cl, rs); else snprintf(t, sizeof t, "%d", rs);
            float kk = H * 0.034f / (float)g_ov.gl, w = ov_fps_len(t, kk), x = cx - w / 2, ty = ytip + H * 0.012f;
            int set = low ? 1 : 0;
            ov_fps_text(cb, 2, t, x, ty, kk); ov_fps_text(cb, set, t, x, ty, kk);
            float by = ty + (float)g_ov.gl * kk + H * 0.012f;
            for (int b = 0; b < nb; b++) {   // a bullet: a body and a tip
                float bw = H * 0.0075f, bx = cx + (b - (nb - 1) / 2.f) * H * 0.022f;
                ov_c3_glow(cb, SP_WHITE, bx - bw, by + H * 0.008f, bx + bw, by + H * 0.030f, 0.85f, H * 0.0015f); ov_c3_glow(cb, SP_WHITE, bx - bw * 0.55f, by, bx + bw * 0.55f, by + H * 0.008f, 0.85f, H * 0.0015f);
            }
            }
            int ac = (sz > 0 ? cl : 0) + rs > 0 ? ov_c3_ammo_col(nm) : -1;   // (c3colpi1) no arrows left: no colour round the crosshair
            if (ac >= 0) {   // the bow: the arrow's kind as a ring round the crosshair
                static int rg = -1; if (rg < 0) { const char *e = getenv("DM_C3_HUD_RING"); rg = !(e && !atoi(e)); }
                if (rg) { float R = H * 0.05f, d = H * 0.0030f; for (int k = 0; k < 56; k++) { float an = (float)k * 6.2831853f / 56.f; if (fabsf(remainderf(an, 3.14159265f)) > 0.70f) continue;   /* (c3archi1) two short arcs, left and right of the crosshair (c3mezzo1 had the lower half circle) */ float rx = W * 0.5f + R * cosf(an), ry = H * 0.5f + R * sinf(an); ov_c3_glow(cb, ac, rx - d, ry - d, rx + d, ry + d, 0.75f, d * 0.9f); } }
            }
        }
    }
}
static void ov_c3_wicon(VkCommandBuffer cb, float x, float y, float w, float h, int bow) {   // (c3menu3) the weapon's icon, in lines, in the box x, y, w x h: bow 1 a bow, 2 a pistol, 3 a grenade, else a rifle
    float lw = fmaxf(2.f, h * 0.09f), my = y + h * 0.5f;
    if (bow == 1) {   // (c3hudfreccia1) the bow: the arrow of the sheet's arrow icon (c3g_freccia): a diagonal shaft, the head up right, the feathers down left
        float u = h * 0.95f, ox = x + w * 0.5f - u * 0.5f, oy = y + h * 0.5f - u * 0.5f, k = 0.70710678f;
        #define AP(fx, fy) ox + u * (fx), oy + u * (fy)
        float tx = 0.92f, ty = 0.08f, sx = 0.14f, sy = 0.86f, hx0 = tx - 0.30f * k, hy0 = ty + 0.30f * k;   // tip, tail (in the box of side u), the head's base
        ov_c3_line(cb, g_wicon_sp, AP(sx + 0.05f, sy - 0.05f), AP(hx0, hy0), lw * 1.5f, 1.f);   // the shaft
        float hb = 0.30f, hx = tx - hb * k, hy = ty + hb * k, wg = 0.17f;   // the head: base centre, its wings across the shaft, filled with lines to the tip
        for (int q = -3; q <= 3; q++) ov_c3_line(cb, g_wicon_sp, AP(tx, ty), AP(hx + wg * k * q / 3.f, hy + wg * k * q / 3.f), lw * 1.3f, 1.f);
        for (int q = 0; q < 2; q++) {   // the feathers: two short strokes back from the shaft, to both sides
            float t = 0.04f + 0.12f * q, bx = sx + (tx - sx) * t * 0.9f + 0.04f, by = sy + (ty - sy) * t * 0.9f - 0.04f;
            ov_c3_line(cb, g_wicon_sp, AP(bx, by), AP(bx - 0.17f * k - 0.10f * k, by + 0.17f * k - 0.10f * k), lw * 1.2f, 1.f);
            ov_c3_line(cb, g_wicon_sp, AP(bx, by), AP(bx - 0.17f * k + 0.10f * k, by + 0.17f * k + 0.10f * k), lw * 1.2f, 1.f);
        }
        #undef AP
        return;
    }
    if (bow == 2) {   // (c3menu4) a pistol: a short slide and a grip, at the right of the box
        ov_c3_line(cb, SP_MINT, x + w * 0.40f, my - h * 0.18f, x + w * 0.95f, my - h * 0.18f, lw * 1.8f, 1.f);
        ov_c3_line(cb, SP_MINT, x + w * 0.48f, my - h * 0.10f, x + w * 0.42f, my + h * 0.38f, lw * 1.6f, 1.f); return; }
    if (bow == 3) {   // (c3menu4) a grenade: a body and its lever
        ov_sprite(cb, SP_RING, x + w * 0.6f, my + h * 0.06f, h * 0.36f, 1.f);
        ov_c3_line(cb, SP_MINT, x + w * 0.6f, my - h * 0.30f, x + w * 0.78f, my - h * 0.42f, lw * 1.2f, 1.f); return; }
    ov_c3_line(cb, SP_MINT, x + w * 0.22f, my - h * 0.12f, x + w * 0.80f, my - h * 0.12f, lw * 1.6f, 1.f);   // the body
    ov_c3_line(cb, SP_MINT, x + w * 0.80f, my - h * 0.10f, x + w, my - h * 0.10f, lw * 0.8f, 1.f);   // the barrel
    ov_c3_line(cb, SP_MINT, x + w * 0.22f, my - h * 0.12f, x, my + h * 0.20f, lw * 1.6f, 1.f);   // the stock
    ov_c3_line(cb, SP_MINT, x + w * 0.42f, my - h * 0.05f, x + w * 0.38f, my + h * 0.35f, lw * 1.2f, 1.f);   // the grip
    ov_c3_line(cb, SP_MINT, x + w * 0.56f, my - h * 0.05f, x + w * 0.58f, my + h * 0.38f, lw * 1.2f, 1.f);   // the clip
}
static void ov_c3_swipe_arrows(VkCommandBuffer cb) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_SWIPE_ARROWS"); on = !(e && !strcmp(e, "0")); }
    int dm_c3_grab_state(void), dm_c3_touch_ui(void) __attribute__((weak)); if (!on || (dm_c3_touch_ui && !dm_c3_touch_ui()) || !dm_c3_grab_state()) return;   // (c3pad4) not with a controller
    float W = (float)g_sext.width, H = (float)g_sext.height, u[3]; if (!ov_c3_pop_box(OV_CTLS, W, H, 1, u)) return;
    float r = u[2], s = r * 0.11f; int dir = u[0] + r * 3.0f < W ? 1 : -1;   // 1: they sit on the right of the circle and point left
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    for (int i = 0; i < 2; i++) {
        float ph = (float)fmod(tt * 1.6 - i * 0.25, 1.0), al = 0.25f + 0.75f * (ph < 0.5f ? ph * 2.f : (1.f - ph) * 2.f);
        float ax = u[0] + dir * r * (1.55f + 0.65f * i);   // the chevron's tip, pointing at the circle
        ov_sprite(cb, dir > 0 ? SP_CHEVL : SP_CHEVR, ax + dir * s * 2.f, u[1], s * 4.8f, al);   // (c3lisce1)
    }
}
// (patch-c3press1) a button held down: a cyan ring round it (the wheel's ring sprite, c3w_sel), so the thumb's press shows. DM_C3_PRESS_RING=0: none
static float g_press[24][6]; static int g_press_n;   // nx2arm-c3: the outlines to draw (centre, half sizes, alpha), after the theme's pass (ov_c3_press_glows)
static void ov_c3_press_glows(VkCommandBuffer cb) { for (int i = 0; i < g_press_n; i++) ov_sprite_wh(cb, g_press[i][5] > 1.5f ? SP_GLOWR : ov_c3_nano() ? SP_KEYG : g_press[i][5] > 0 ? SP_GLOWR : SP_GLOW, g_press[i][0], g_press[i][1], g_press[i][2], g_press[i][3], g_press[i][4]); g_press_n = 0; }
static void ov_c3_press_rings(VkCommandBuffer cb, const ov_theme *t) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_PRESS_RING"); on = !(e && !atoi(e)); }
    if (!on || (dm_c3_sw && !dm_c3_sw(C3SW_RING))) return;   // nx2arm-c3: the Crysis tab's switch
    const ov_tsprite *ring = NULL; for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 17) { ring = &t->sp[j]; break; }   // (its own cyan ring; else the wheel's)
    if (!ring) for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == OV_N + 12) { ring = &t->sp[j]; break; }
    if (!ring) return;
    uint32_t dm_c3_ctx_mask(void); if (dm_c3_ctx_mask() != ~0u) return;   // (press2: the game's pad only; the menus' plain letters go light grey when pressed)
    const ov_ctl *L = OV_LAYOUTS[t->layout]; float W = (float)g_sext.width, H = (float)g_sext.height;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (dm_c3_car_pad() && ov_c3_car(c) >= 0) continue;   // (c3auto) their lit cap says it
        int cloak = c->kind == OV_BUTTON && c->btn == DM_BTN_R && dm_c3_suit && dm_c3_suit() == 2;   // nx2arm-c3: the cloak on: its button keeps the outline (beating) as long as it lasts
        if (ov_c3_aimbare(t, c)) continue;   // (c3mira1) no key, no outline
        if (c->kind == OV_BUTTON && (c->btn == DM_BTN_R || c->btn == DM_BTN_B) && ov_c3_own(c)) continue;   // (c3giro1) the small circle and the arrows: no outline round them
        if (c->kind != OV_BUTTON || c->btn == DM_C3_BTN_WHEEL || ov_off(c) || (dm_overlay_gone && dm_overlay_gone(t->layout, i)) || (!dm_overlay_pressed(i, 0) && !cloak)) continue;
        float a = 1.f; if (cloak && !dm_overlay_pressed(i, 0)) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); a = 0.55f + 0.45f * (0.5f + 0.5f * cosf((float)fmod((double)ts.tv_sec + ts.tv_nsec / 1e9, 1.2) / 1.2f * 6.2831853f)); }
        float b[4]; ov_box(c, W, H, b); (void)ring;
        // nx2arm-c3: the outline follows the key cap's own size (its idle sprite in the theme, so a wide or small key gets its own), a cyan fade
        float kk = ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), cw = b[2], ch = b[3];
        for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == OVT_IDLE) { cw = t->sp[j].w / t->scale * kk / 2; ch = t->sp[j].h / t->scale * kk / 2; break; }   // the key cap: its first idle sprite (the icon comes after it, and may be larger)
        if (c->name && !strncmp(c->name, "dpad_", 5)) { cw = fmaxf(cw, b[2] * 0.90f); ch = fmaxf(ch, b[3] * 0.90f); }   // (the d-pad's single keys, the bow among them, are drawn larger than their cap sprite says)
        int fire = c->btn == DM_BTN_ZR && ov_c3_own(c); if (fire) ch = cw = cw * 1.02f;   // (c3tondo2, c3sparo2) the fire key is a ring, in both looks
        if (g_press_n < 24) { g_press[g_press_n][0] = b[0]; g_press[g_press_n][1] = b[1]; g_press[g_press_n][2] = cw * 1.00f / 0.74f; g_press[g_press_n][3] = ch * 1.00f / 0.74f;   /* the edge on the key cap's outer border */ g_press[g_press_n][4] = a; g_press[g_press_n][5] = fire ? 2.f : c->btn == DM_BTN_LS ? 1.f : 0.f; /* (c3tondo1; c3melee1: the melee key is a square key in Colour too) */ g_press_n++; }
    }
}
// patch-c3wsel2: the wheel in the layout editor (front_android.c dm_c3_wheel_ed): open while its button is chosen or a button is dragged; its 6 places, the
// empty ones as faint rings, the one under the finger in the bright ring; an icon dragged out of a place follows the finger (faint when it would go back on the pad)
int dm_c3_wheel_ed(int *item, float *fx, float *fy, int *hover) __attribute__((weak));
static void ov_c3_wheel_edit_draw(VkCommandBuffer cb, const ov_theme *t) {
    int item = -1, hover = -1; float fx = 0, fy = 0;
    if (!dm_c3_wheel_ed || !dm_c3_wheel_ed(&item, &fx, &fy, &hover)) return;
    const ov_ctl *L = OV_LAYOUTS[t->layout], *wc = NULL; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_C3_BTN_WHEEL) wc = &L[i];
    if (!wc) return;
    const ov_tsprite *bg = NULL, *ring = NULL; for (int j = 0; j < t->n; j++) { if (t->sp[j].ctl == OV_N + 11) bg = &t->sp[j]; else if (t->sp[j].ctl == OV_N + 12) ring = &t->sp[j]; }
    float W = (float)g_sext.width, H = (float)g_sext.height, g[4]; ov_c3_wheel_geom(wc, W, H, g);
    int ci[OV_C3_WHEEL_N], n = ov_c3_wheel_list(ci);
    ov_c3_wheel_disc(cb, t, bg, g[0], g[1], 2 * ov_c3_wheel_outer(g), 0.85f);
    for (int i = 0; i < n; i++) {
        float a = ov_c3_wheel_angle(i, n), x = g[0] + cosf(a) * g[2], y = g[1] + sinf(a) * g[2];
        if (i == hover) ov_c3_wheel_disc(cb, t, ring, x, y, g[3] * 1.55f, 1.f);
        else if (ci[i] < 0 || ci[i] == item) ov_c3_wheel_disc(cb, t, ring, x, y, g[3] * 1.2f, 0.30f);   // an empty place
        if (ci[i] >= 0 && ci[i] != item) ov_c3_wheel_look(cb, t, ci[i], 0, 0, x, y, g[3], 0.9f);
    }
    if (item >= 0 && item < OV_N) {
        float d = hypotf(fx - g[0], fy - g[1]); int out = d > ov_c3_wheel_outer(g) * 1.05f;
        ov_c3_wheel_look(cb, t, item, 1, 0, fx, fy, g[3] * 1.15f, out ? 0.55f : 1.f);
    }
}
static void ov_c3_wheel_dots(VkCommandBuffer cb) {   // (c3croce4) (the procedural texture bound) the dots of the wheel's ring (the skin's picture, 140 pixels: dots at 43 from its middle, 13 of radius) in their actions' colours
    for (; g_weyen > 0; g_weyen--) { const float *q = g_weye[g_weyen - 1]; ov_sprite(cb, SP_EYEW, q[0], q[1], q[2], q[3]); }   // (c3occhio4, c3occhio7)
    if (!g_wdot.on) return; g_wdot.on = 0; float u = g_wdot.d / 140.f, r = 12.5f * u;
    for (int i = 0; i < 4; i++) { float a = ov_c3_wheel_angle(i, 4), x = g_wdot.x + cosf(a) * 43.f * u, y = g_wdot.y + sinf(a) * 43.f * u; ov_c3_rrect(cb, g_wdot.sp[i], x - r, y - r, x + r, y + r, r, g_wdot.a); }
}
static void ov_c3_wheel_name(VkCommandBuffer cb) {   // (the procedural texture bound) the chosen action's name in the middle of the open wheel
    int ci[OV_C3_WHEEL_N], n = ov_c3_wheel_list(ci);
    if (!g_c3w_open || g_c3w_sel < 0 || g_c3w_sel >= n || !g_ov.gl) return;
    if (!dm_c3_act || dm_c3_act() == 0) return;   // (c3menu6) the cross: icons only, no names (the old wheel keeps them)
    if (ci[g_c3w_sel] < 0) return;
    const char *s = ov_c3_wheel_label(ci[g_c3w_sel]); if (!*s) return; float inner = 2 * (g_c3w_g[2] - 0.55f * g_c3w_g[3]), kk = g_c3w_g[3] * 0.30f / (float)g_ov.gl, w = ov_fps_len(s, kk);
    if (w > inner * 0.95f && w > 0) { kk *= inner * 0.95f / w; w = ov_fps_len(s, kk); }
    float x = g_c3w_g[0] - w / 2, y = g_c3w_g[1] - (float)g_ov.gl * kk / 2;
    ov_fps_text(cb, 2, s, x, y, kk); ov_fps_text(cb, 0, s, x, y, kk);
}
// patch-c3hub1 (NxBridge, Crysis 3): the gear's row (front_android.c dm_c3_hub; overlay_layout.h ov_c3_hub_*): open, the gear in a light ring and under it three
// icons on dark discs, in the skin's key cap (pressed under the finger): Menu Crysis (+'s icon), Menu tuta (−'s), nx2Arm (the gear's), each with its name under it.
// Shut, the gear's ring pulses when the game asks for + or − (they are not on the game's pad any more). The theme's texture bound
int dm_c3_hub(int *item) __attribute__((weak));
static const char *const C3H_CTL[OV_C3_HUB_N] = {"plus", "minus", "menu"};
static const uint32_t C3H_ASK[OV_C3_HUB_N] = {DM_BTN_PLUS, DM_BTN_MINUS, 0};
static int g_c3h_open; static float g_c3h_o[OV_C3_HUB_N][3];   // for the names (ov_c3_hub_names, with the procedural texture)
int dm_c3_hub_items(int *out) __attribute__((weak));   // (patch-c3hub2) front_android.c: the row's icons for this pad
static int g_c3h_n, g_c3h_id[OV_C3_HUB_N];
static float g_gearask;   // how bright the red under the gear is, 0 none
static void ov_c3_gear_glow(VkCommandBuffer cb, float x, float y, float r) {   // (the procedural texture bound) one red circle that fades to its edge: thin discs one over the other
    float a = g_gearask; g_gearask = 0; if (a <= 0) return;
    for (int i = 0; i < 16; i++) ov_sprite(cb, SP_RDISC, x, y, r * (0.40f + 1.70f * (float)(i + 1) / 16.f), a * 0.050f);
}
static void ov_c3_hub_draw(VkCommandBuffer cb, const ov_theme *t) {
    int item = -1, st = dm_c3_hub ? dm_c3_hub(&item) : 0; if (!st) return;
    const ov_ctl *L = OV_LAYOUTS[t->layout], *m = ov_c3_hub_ctl(L); if (!m || ov_off(m)) return;
    const ov_tsprite *bg = NULL, *ring = NULL, *cap[2] = {NULL, NULL}; int ci[OV_C3_HUB_N], wc = -1, its[OV_C3_HUB_N], n = dm_c3_hub_items ? dm_c3_hub_items(its) : 0;
    for (int j = 0; j < OV_N; j++) if (!strcmp(L[j].name, "ruota")) wc = j;
    for (int j = 0; j < t->n; j++) {
        const ov_tsprite *s = &t->sp[j];
        if (s->ctl == OV_N + 11) bg = s; else if (s->ctl == OV_N + 12) ring = s;
        else if (s->ctl == wc && s->state == OVT_IDLE && !cap[0]) cap[0] = s; else if (s->ctl == wc && s->state == OVT_HELD && !cap[1]) cap[1] = s;   // (the wheel's key cap)
    }
    for (int i = 0; i < OV_C3_HUB_N; i++) { ci[i] = -1; for (int j = 0; j < OV_N; j++) if (!strcmp(L[j].name, C3H_CTL[i])) { ci[i] = j; break; } }
    uint32_t ask = 0; for (int i = 0; i < n; i++) ask |= C3H_ASK[its[i]];   // (patch-c3hub2) the gear pulses for + or − only when its row has them
    uint32_t dm_c3_hint_mask(void); uint32_t hm = c3_hub_blink_on() ? dm_c3_hint_mask() & ask : 0;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double tt = (double)ts.tv_sec + ts.tv_nsec / 1e9;
    float pz = 0.5f - 0.5f * cosf((float)(fmod(tt, 1.2) / 1.2 * 6.283185307)), W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(m, W, H, b);
    // (patch-c3hub3) asked for + or −: the gear blinks as long as the game's message is there (c3cervello1: no tail of 8 s after it), two rings, the outer one growing, fully on and off every 0.6 s
    static int64_t ask_t; int64_t nowns = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; static uint32_t was;
    if (hm && !was && c3_blink_start_ok(nowns, hm)) ask_t = nowns; was = hm;
    if (!c3_hub_blink_on()) ask_t = 0;   // (c3noblink4) a game menu opened (the suit's, the objectives): the blink in flight stops at once and does not come back
    static uint32_t lastm; if (hm) lastm = hm;   // (c3tabrow6) which of + and − the game asked for last
    // (c3dentro1) the user: the gear or the tab blinked, the row was opened, and the asked key in it stopped almost at once (it followed the game's message, gone by then). Decided as the row
    // opens, asked in the last 20 s, and kept as long as the row is open: the key to press is always the one that blinks. Pressed, the row closes
    static uint32_t openm; static int wasopen; if (st == 2 && !wasopen) openm = ask_t && nowns - ask_t < 20000000000LL ? lastm : 0; wasopen = st == 2;
    uint32_t askm = st == 2 ? openm | hm : 0;
    int blink = st != 2 && hm && !ov_c3_hub_in_tab();   // (c3tabrow5: in the tab only its frame blinks)
    if (st == 2 && !ov_c3_hub_in_tab() && !ov_c3_pm()) { }   // (c3menutasti1) the user: no big ring round the gear   // (c3pm1: with + and - always shown no disc round the gear)   // (c3tabrow1: in the tab, no disc round the gear)
    else if (blink) { float bz = 0.5f - 0.5f * cosf((float)(fmod(tt, 1.2) / 1.2 * 6.283185307));   // (c3rossosfumato) the user: not the two light blue rings any more: one soft red circle, at the other keys' pace
        g_gearask = 0.15f + 0.85f * bz; }   // (c3rossosfumato) drawn under the gear in the next picture (ov_c3_gear_glow)
    if (st != 2) return;
    for (int p = 0; p < n; p++) {
        int i = its[p]; float o[3]; ov_c3_hub_item(m, W, H, p, n, o); for (int k = 0; k < 3; k++) g_c3h_o[p][k] = o[k]; g_c3h_id[p] = i;
        int on = i == item;   // (c3menutasti1) the user: more like the other keys: the look's own key cap, its picture in one colour and its name under it; no coloured rings, no pixel letters
        if (ov_c3_pm()) ov_c3_wheel_disc(cb, t, bg, o[0], o[1], o[2] * 1.35f, 0.9f);
        else ov_c3_wheel_disc(cb, t, cap[on && cap[1] ? 1 : 0], o[0], o[1], o[2], 1.f);
        if ((C3H_ASK[i] & askm) && !on && !ov_c3_redcap(cb, t, o[0], o[1], o[2], pz)) ov_c3_wheel_disc(cb, t, ring, o[0], o[1], o[2] * 1.45f, 0.25f + 0.75f * pz);   // asked for: the red beats, as on the other keys
        if (ci[i] >= 0 && i != 2) for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == ci[i] && t->sp[j].state == OVT_IDLE) { ov_c3_wheel_disc(cb, t, &t->sp[j], o[0], o[1], o[2] * (i ? 0.74f : 1.20f), 1.f); break; }   // (the + fills less of its picture)
    }
    g_c3h_n = n; g_c3h_open = 1;
}
static void ov_c3_hub_names(VkCommandBuffer cb) {   // (the procedural texture bound) each icon's name under it
    if (!g_c3h_open || !g_ov.gl) return;
    for (int i = 0; i < g_c3h_n; i++) {   // (patch-c3hub2: place i, its icon g_c3h_id[i])
        int id = g_c3h_id[i]; float x = g_c3h_o[i][0], y = g_c3h_o[i][1], D = g_c3h_o[i][2], *sp = g_ov.sp[SP_LBL0 + id];
        if (id == 2) ov_sprite(cb, SP_SLID, x, y, D * 0.27f, 1.f);   // nx2Arm's own picture (the gear's is the button that opens this row)
        if (ov_c3_pm()) continue;
        float k = ov_c3_hub_in_tab() ? 0.80f : 1.f; ov_sprite_wh(cb, SP_LBL0 + id, x, y + D * 0.49f + sp[3] * k * (ov_c3_hub_in_tab() ? 0.95f : 1.15f), sp[2] * k, sp[3] * k, 1.f);   // its name, under the key
    }
}
static void ov_c3_slowlight(VkCommandBuffer cb, float W, float H, int64_t now, int shown) {   // (c3lento1) the user: nothing told that the weapon menu slows the time down: the edges darken and take a faint light in the keys' mint, in and out in 0.3 s. Under the keys
    int dm_c3_slow_now(void) __attribute__((weak)); static float k; static int64_t last; float dt = last ? (float)(now - last) / 1e9f : 0; last = now; if (dt > 0.1f) dt = 0.1f;
    int on = shown && dm_c3_slow_now && dm_c3_slow_now(); k = fminf(1.f, fmaxf(0.f, k + (on ? dt : -dt) / 0.3f)); if (k <= 0 || !shown) return;
    enum { N = 22 }; float D = H * 0.17f, e = k * k * (3 - 2 * k);
    for (int i = 0; i < N; i++) {   // frames one inside the other, fainter inwards
        float a0 = roundf(D * (float)i / N), a1 = roundf(D * (float)(i + 1) / N), u = 1.f - ((float)i + 0.5f) / N; if (a1 <= a0) continue;
        for (int p = 0; p < 2; p++) { int sp = p ? SP_MINT : SP_BLACK; float a = e * (p ? 0.26f * u * u * u : 0.50f * u); if (a < 0.004f) continue;
            ov_block(cb, sp, a0, a0, W - a0, a1, a); ov_block(cb, sp, a0, H - a1, W - a0, H - a0, a); ov_block(cb, sp, a0, a1, a1, H - a1, a); ov_block(cb, sp, W - a1, a1, W - a0, H - a1, a); }
    }
}
static void ov_render(VkCommandBuffer cb, int mode, int menu, int fps) {
    float W = (float)g_sext.width, H = (float)g_sext.height, op = dm_overlay_opacity();
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t now = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    g_c3w_open = 0; g_c3h_open = 0;   // (patch-c3wheel1 / c3hub1: ov_c3_wheel_draw and ov_c3_hub_draw set them again)
    int edit = menu >= 0 && !(menu & OVT_ST) && (menu & OVE_ST);   // the layout editor: the gamepad over the held frame, every control (shown or not)
    if (edit) mode = 1;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1];
    int solo = menu >= 0 && dm_c3_solo && dm_c3_solo(); if (solo) { g_fg_menu = now; menu = -1; }   // (c3riga1) one row of the menu over the picture as it is in play
    if (menu >= 0) g_fg_menu = now;   // (the counter's graph skips the interval across the menu)
    if (menu >= 0 && !edit) {   // paused: the frame dimmed, the panel, and the menu button (which closes it)
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.55f);
        if (fps && !(menu & OVT_ST)) ov_fps(cb, now);   // (the counter's preview on the Counter and Style tabs: under the panel, which stays readable; not over a game's text entry, OVT_ST)
        float r[4]; ov_menu_rect(W, H, r);
        ov_rect(cb, r[0], r[1], r[0] + r[2], r[1] + r[3], 0, (float)(g_ov.h + g_ov.sh), (float)g_ov.pw, (float)(g_ov.h + g_ov.sh + g_ov.ph), 1);
    } else if (edit) {
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.30f);
        if (menu & OVE_GRID_ON) {
            float y0 = 0, bh = H; ov_band(W, H, &y0, &bh);   // (the snap grid of ov_drag_place: over the band under the picture, if any)
            float step = bh / OVE_GRID_ROWS, t = fmaxf(1, H * 0.001f);
            for (int i = 1; i * step < W; i++) { float x = i * step; ov_block(cb, SP_WHITE, x - t / 2, y0, x + t / 2, H, 0.20f); }
            for (int i = 1; i < OVE_GRID_ROWS; i++) { float y = y0 + i * step; ov_block(cb, SP_WHITE, 0, y - t / 2, W, y + t / 2, 0.20f); }
        }
    }
    if (dm_is_c3()) ov_c3_slowlight(cb, W, H, now, menu < 0);
    const ov_theme *th = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; int tbound = 0;   // (the theme's texture bound)
    int dm_c3_scene_hide(void) __attribute__((weak)); int scn = th && menu < 0 && mode == 1 && dm_is_c3() && dm_c3_scene_hide && dm_c3_scene_hide();
    { static int was; if (scn != was) { was = scn; static int n; if (n++ < 200) VKLOG("[c3scene] the pad %s", scn ? "hidden but for Y" : "shown again"); } }
    if (scn) {   // (c3scena1) the Y key alone; the rest of the overlay (mode 0) is not drawn
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); g_c3_drawedit = 0; g_scn = 1;
        float so = op; { uint32_t dm_c3_hint_mask(void); if (!(dm_c3_hint_mask() & DM_BTN_Y)) { float ph = 0.5f - 0.5f * cosf((float)(now % 2400000000LL) / 2400000000.f * 6.2831853f); so = fmaxf(op, 0.8f) * (0.30f + 0.70f * ph); } }   // (c3scena2) it can be skipped: slow and in the key's own look, not red (a scene is being watched); once the game asks for it, red as every asked key
        g_scn_a = so; ov_theme_draw(cb, th, so); g_scn = 0;
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); ov_c3_letters(cb, th); g_scn_a = -1; mode = 0; }
    if ((menu < 0 || edit) && mode == 1 && th) {
        const ov_tsprite *c3s[5] = {NULL, NULL, NULL, NULL, NULL}; for (int j = 0; j < th->n; j++) if (th->sp[j].ctl >= OV_N && th->sp[j].ctl <= OV_N + 4) c3s[th->sp[j].ctl - OV_N] = &th->sp[j];
        if (menu < 0 && !c3s[0]) ov_c3_use_draw(cb, OV_LAYOUTS[th->layout]);   // (patch-c3use1: il tasto USA / PRENDI; a skin without its icon: the plain green one)
        if (menu < 0 && !c3s[2]) ov_c3_use_draw1(cb, OV_LAYOUTS[th->layout], 1);   // (patch-c3use6: AFFERRA, the same without its icon)
        if (menu < 0) { ov_c3_map_cover(cb); ov_c3_caps_under(cb, OV_LAYOUTS[th->layout]); if (!ov_c3_back_has_theme(th)) ov_c3_back_draw(cb); ov_c3_use_under(cb, OV_LAYOUTS[th->layout]); ov_c3_wmhex_under(cb, th); ov_c3_own_under(cb, th, edit); }   // nx2arm-c3: the USE circle / key (the procedural texture is still bound here)
        else if (edit) { ov_c3_wmhex_under(cb, th); ov_c3_own_under(cb, th, 1); }   // (c3aree2; c3editor2)
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1;
        g_c3_drawedit = edit; ov_theme_draw(cb, th, op);   // (patch-c3sep2)
        if (menu < 0 && (c3s[0] || c3s[2])) ov_c3_use_theme(cb, th, c3s);   // (patch-c3use2: le icone della skin)
        if (menu < 0) ov_c3_press_rings(cb, th);   // (patch-c3press1)
        if (menu < 0) ov_c3_r3left_draw(cb, th);   // (c3giro1)
        if (menu < 0) ov_c3_wheel_draw(cb, th, op);   // (patch-c3wheel1) the actions' wheel, over the controls
        else if (edit) ov_c3_wheel_edit_draw(cb, th);   // (patch-c3wsel2) the editor's wheel
    } else if ((menu < 0 || edit) && mode == 1) {   // without a theme: the outlines (their opacity: 60% looks as they always did), the knobs and the glows
        float fo = fminf(1, op / 0.6f);
        if (menu < 0) { ov_c3_use_draw(cb, OV_CTLS); ov_c3_use_draw1(cb, OV_CTLS, 1); }   // (patch-c3use1 / c3use6)
        ov_rect(cb, 0, 0, W, H, 0, 0, (float)g_ov.w, (float)g_ov.h, fo);
        for (int i = 0; i < OV_N; i++) { const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, W, H, b); if (ov_off(c)) continue;
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) {
                float dx, dy; dm_overlay_knob(c->kind == OV_STICK_R, &dx, &dy); float travel = b[2] * (1 - OV_KNOB);   // the knob's edge reaches the ring
                // Stick area half screen: the ring is in the raster at the stick's place, so a stick held elsewhere gets a faint disc there under its knob
                if (dm_overlay_stick_at(c->kind == OV_STICK_R, W, H, b)) ov_sprite(cb, SP_DISC, b[0], b[1], b[2], 0.25f * fo);
                ov_sprite(cb, i, b[0] + dx * travel, b[1] + dy * travel, b[2] * OV_KNOB, fo);
            } else if (c->kind == OV_BUTTON) { float g = ov_glow(dm_overlay_pressed(i, 0), now); if (g <= 0) continue;
                if (!ov_round(c)) ov_sprite(cb, i, b[0], b[1], b[2], g); else ov_sprite(cb, SP_DISC, b[0], b[1], b[2] * 0.93f, g); }
            else if (c->kind == OV_DPAD) for (int k = 0; k < 4; k++) {
                float g = ov_glow(dm_overlay_pressed(i, OV_DPAD_BITS[k]), now), ox, oy, dr; if (g <= 0) continue;
                ov_dpad_dir(k, &ox, &oy, &dr); ov_sprite(cb, SP_DISC, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2] * 0.93f, g);
            }
        }
    }
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && mode && !ov_off(&OV_CTLS[i]) && !(dm_c3_tab_on && dm_c3_tab_on())) {   // (c3tab1: not while the tab stands for it) the menu button, on top of the controls, where the player put it (not with DM_MENU_BUTTON=0)
        float ma = mode == 1 && (menu < 0 || edit) ? fmaxf(op, 0.5f) : OV_MENU_ALPHA;   // (findable at any opacity)
        { float o[4]; if (dm_is_c3() && ov_c3_pill_box(th ? OV_LAYOUTS[th->layout] : OV_CTLS, W, H, o)) {   // (c3pill1)
            if (tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); tbound = 0; }
            int held = dm_overlay_pressed(i, 0) != 0; float k = held ? 1.07f : 1.f, a = held ? 1.f : menu >= 0 || dm_c3_ctx_mask() == ~0u ? fmaxf(ma, 0.80f) : ma;   // (in play and over the menu well visible; on the game's menus and films as faint as the gear was)
            ov_sprite_wh(cb, SP_PILL, o[0], o[1], o[2] * k, o[3] * k, a); if (g_gearask > 0) ov_sprite_wh(cb, SP_PILLR, o[0], o[1], o[2] * k, o[3] * k, g_gearask); g_gearask = 0; continue; } }
        if (th && g_gearask > 0) { float gb[4]; ov_box(&OV_LAYOUTS[th->layout][i], W, H, gb);
            if (tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); tbound = 0; } ov_c3_gear_glow(cb, gb[0], gb[1], fmaxf(gb[2], gb[3])); }
        if (th) { if (!tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1; }
                  ov_theme_menu(cb, th, i, ma); continue; }
        const ov_ctl *c = &OV_CTLS[i]; float b[4], g = ov_glow(dm_overlay_pressed(i, 0), now); ov_box(c, W, H, b);
        ov_sprite(cb, i, b[0], b[1], b[2], ma);
        if (g > 0) ov_sprite(cb, i, b[0], b[1], b[2], g);
    }
    { int hit; if (th && menu < 0 && mode == 1 && ov_c3_hub_in_tab() && dm_c3_hub && dm_c3_hub(&hit) == 2) {   // (c3tabrow3) the open tab's ground, full, under its icons: the game's HUD (the ammo) does not show through
        if (tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL); tbound = 0; }
        float r[4]; ov_c3_tab_rect_open(W, H, r); int rnd = !ov_c3_nano(); ov_c3_tab_fill(cb, SP_BLACK, roundf(r[0]), roundf(r[0] + r[2]), roundf(r[3]), H * (rnd ? 0.024f : 0.020f), rnd, 0.70f); } }
    if (th && menu < 0 && mode == 1) {   // (patch-c3hub1) the gear's row, over everything
        if (!tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1; }
        ov_c3_hub_draw(cb, th);
        ov_c3_back_theme(cb, th);   // nx2arm-c3
    }
    if (tbound) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);   // the rest is the procedural texture's
    if (th && menu < 0 && mode == 1 && !dm_c3_car_pad()) ov_c3_letters(cb, th);   // (c3letters1) the letters of the A, B, X, Y keys, over the theme's icons
    ov_c3_wheel_dots(cb);   // (c3croce4)
    if (menu < 0 && !scn) ov_c3_swipe_arrows(cb);   // (c3freccia1)
    for (; g_carqn > 0; g_carqn--) { const float *q = g_carq[g_carqn - 1]; ov_sprite(cb, SP_CAR0 + g_carn[g_carqn - 1], q[0], q[1], q[2], q[3]); }   // (c3auto)
    {   // (c3giro4, c3esplo2) the explosives key's icon: the launcher (amber) over the C4 (red); white in the Nanosuit look
        int gst = dm_c3_icostyle && dm_c3_icostyle() == 1;
        for (int q = 0; q < g_xn; q++) ov_sprite(cb, gst ? SP_XPW : SP_XPC, g_xq[q][0], g_xq[q][1], g_xq[q][2] * 0.5f, g_xq[q][3]);   // (c3lisce1)
        g_xn = 0;
    }
    if (menu < 0 && !scn) ov_c3_hud(cb);   // (patch-c3hud1)
    {   // (c3cerchio1) the user: nothing showed the aim switch on: a ring round the aim key's sight, centred on the sight (7 texels right of the key's middle in the Colour sheet)
        int dm_c3_zl_on(void) __attribute__((weak)); uint32_t dm_c3_ctx_mask(void);
        if (menu < 0 && !scn && mode == 1 && th && th->layout == 1 && dm_c3_zl_on && dm_c3_ctx_mask() == ~0u)
            for (int i = 0; i < OV_N; i++) { const ov_ctl *c = &OV_CTLS[i]; if (c->kind != OV_BUTTON || c->btn != DM_BTN_ZL || ov_off(c) || (dm_overlay_gone && dm_overlay_gone(dm_overlay_layout(), i))) continue;
                int pr = ov_c3_aimbare(th, c) && dm_overlay_pressed(i, 0) != 0, lk = dm_c3_zl_on(); if (!pr && !lk) break;
                float b[4]; ov_box(c, W, H, b); float u = ov_band_h(W, H) / th->dh * dm_overlay_scale() * ov_cscale(c) / th->scale, ax = b[0] + (ov_c3_nano() ? 0.f : 7.f) * u;
                if (lk) ov_sprite(cb, ov_c3_nano() ? SP_AIMN : SP_AIMC, ax, b[1], 80.f * u, 0.95f);
                if (pr) ov_sprite(cb, SP_GLOWR, ax, b[1], 80.f * u / 0.74f, 1.f);   // (c3mira4) the user: the finger on it: the cyan outline of every pressed key, round as the fire key's. It has no cap, and had none
                break; }
    }
    if (menu < 0 && !scn) ov_c3_press_glows(cb);   // nx2arm-c3: the pressed keys' cyan outlines (the procedural texture bound again)
    if (menu < 0) { ov_c3_wheel_name(cb); ov_c3_hub_names(cb); }   // (patch-c3wheel1 / c3hub1)
    if (edit) {   // every control's box faintly, the chosen one in the accent colour; the toolbar; the prompt over a darker frame
        int sel = (menu >> 8 & 255) - 1; float t = fmaxf(2, H * 0.003f);
        for (int i = 0; i < OV_N; i++) { float b[4]; ov_box(&OV_CTLS[i], W, H, b);
            if (OV_CTLS[i].kind == OV_MENU && ov_c3_hub_on()) continue;   // (c3edpad3) the gear is not a key to place: no touch area shown
            if (!ov_c3_ctx_shows(&OV_CTLS[i], dm_c3_ctx_mask())) continue;   // (patch-c3ctx3) not on the pad being changed
            if (dm_overlay_gone && dm_overlay_gone(dm_overlay_layout(), i)) continue;   // (patch-c3gone1)
            if (ov_off(&OV_CTLS[i])) continue;   // nx2arm-c3: hidden in a menu's editor: not drawn at all
            int dm_c3_hit_area(int, float, float, float *) __attribute__((weak)); float ha[3];
            if (dm_c3_hit_area && dm_c3_hit_area(i, W, H, ha)) {   // (c3aree2) the key's real touch area, the shape of its picture
                if (dm_overlay_hidden(dm_overlay_layout(), i)) ov_c3_rrect(cb, SP_BLACK, b[0] - ha[0], b[1] - ha[1], b[0] + ha[0], b[1] + ha[1], ha[2], 0.60f);
                ov_c3_rrect(cb, SP_WHITE, b[0] - ha[0], b[1] - ha[1], b[0] + ha[0], b[1] + ha[1], ha[2], i == sel ? 0.45f : 0.15f); continue; }
            if (dm_overlay_hidden(dm_overlay_layout(), i)) ov_block(cb, SP_BLACK, b[0] - b[2], b[1] - b[3], b[0] + b[2], b[1] + b[3], 0.60f);   // hidden in play: darkened here
            // patch-c3run5 (NxBridge): al posto del rettangolo, un disco grande quanto l'area di tocco vera (tonda): chiaro, piu' acceso per il comando scelto
            { float rr = fminf(b[2], b[3]); (void)t; ov_sprite(cb, SP_DISC, b[0], b[1], rr, i == sel ? 0.45f : 0.15f); } }
        int dm_c3_we_lit(void) __attribute__((weak)); int wl = dm_c3_we_lit ? dm_c3_we_lit() : 0;
        if (wl) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && OV_CTLS[i].btn == DM_C3_BTN_WHEEL) {   // (c3croce5) the user: a light on the wheel's key while a key that can go in is dragged
            float b[4]; ov_box(&OV_CTLS[i], W, H, b); float q = fminf(b[2], b[3]); if (wl > 1) ov_sprite(cb, SP_DISC, b[0], b[1], q * 1.15f, 0.35f); ov_sprite(cb, SP_GLOWR, b[0], b[1], q * 1.15f / 0.78f, wl > 1 ? 1.f : 0.75f); break; }
        if ((menu & OVE_DRAGGING) && sel >= 0 && sel < OV_N) { float b[4]; ov_box(&OV_CTLS[sel], W, H, b); float g = fmaxf(1, H * 0.0018f);   // (c3edpad1) two lines through the dragged control: what it is level with
            ov_block(cb, SP_ACCENT, 0, b[1] - g / 2, W, b[1] + g / 2, 0.55f); ov_block(cb, SP_ACCENT, b[0] - g / 2, 0, b[0] + g / 2, H, 0.55f); }
        float tb[4], pr[4], a[4], p[4], y0 = (float)(g_ov.h + g_ov.sh); ov_ed_rects(tb, pr); ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, p);
        if (!(menu & OVE_DRAGGING)) ov_rect(cb, a[0], a[1], a[0] + a[2], a[1] + a[3], tb[0], y0 + tb[1], tb[0] + tb[2], y0 + tb[1] + tb[3], 1);   // (c3edpad1) out of the way while a control is dragged
        if (menu & 1) {
            ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
            ov_rect(cb, p[0], p[1], p[0] + p[2], p[1] + p[3], pr[0], y0 + pr[1], pr[0] + pr[2], y0 + pr[1] + pr[3], 1);
        }
    }
    if (solo) { float r[4]; ov_menu_rect(W, H, r); ov_rect(cb, r[0], r[1], r[0] + r[2], r[1] + r[3], 0, (float)(g_ov.h + g_ov.sh), (float)g_ov.pw, (float)(g_ov.h + g_ov.sh + g_ov.ph), 1); return; }
    if (fps && menu < 0) ov_fps(cb, now);
}
// the theme's atlas for a layout into its texture, once (overlay_theme.c reads it at the first present that shows the gamepad in that layout): copied in this
// present's command buffer; its staging buffer goes at a later present, once the copy has run (its slot's fence signalled, or the slot came round again)
static void ov_theme_upload(VkCommandBuffer cb, uint32_t k, int lay) {
    typeof(g_tt[0]) *T = &g_tt[lay];
    if (T->up && (k == T->upk || vkWaitForFences(V.dev, 1, &g_pfence[T->upk], 1, 0) == VK_SUCCESS)) { vkDestroyBuffer(V.dev, T->up, NULL); vkFreeMemory(V.dev, T->upm, NULL); T->up = VK_NULL_HANDLE; }
    if (T->ready) return;
    const ov_theme *t = dm_overlay_theme(lay); T->ready = -1;
    if (!t || !t->px) return;
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {(uint32_t)t->w, (uint32_t)t->h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VKCHK(vkCreateImage(V.dev, &ic, NULL, &T->img)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, T->img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &T->mem)); VKCHK(vkBindImageMemory(V.dev, T->img, T->mem, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, T->img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VKCHK(vkCreateImageView(V.dev, &vi, NULL, &T->view));
    VkDeviceSize n = (VkDeviceSize)t->w * t->h * 4;
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
    VKCHK(vkCreateBuffer(V.dev, &bc, NULL, &T->up)); VkMemoryRequirements bq; vkGetBufferMemoryRequirements(V.dev, T->up, &bq);
    VkMemoryAllocateInfo bi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, bq.size, vk_mem_type(bq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &bi, NULL, &T->upm)); VKCHK(vkBindBufferMemory(V.dev, T->up, T->upm, 0));
    void *px; VKCHK(vkMapMemory(V.dev, T->upm, 0, VK_WHOLE_SIZE, 0, &px)); memcpy(px, t->px, (size_t)n);   // (freeing the memory unmaps it)
    dm_overlay_theme_done(t);
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_ov.pool, 1, &g_ov.dsl};
    if (vkAllocateDescriptorSets(V.dev, &da, &T->set)) { VKRED_ONCE(95, "overlay theme descriptor set failed: the gamepad is drawn without its theme"); return; }
    VkDescriptorImageInfo ii = {g_ov.samp, T->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, T->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, T->img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy c = {0, (uint32_t)t->w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)t->w, (uint32_t)t->h, 1}};
    vkCmdCopyBufferToImage(cb, T->up, T->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    T->t = t; T->upk = k; T->ready = 1;
}
static int overlay_ready(VkCommandBuffer cb, uint32_t k, int menu) {   // k: this present's slot (its fence is not signalled yet)
    uint32_t w = g_sext.width / 2, h = g_sext.height / 2; int lay = dm_overlay_layout();
    if (!g_ov.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b}; VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_ov.dsl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ov_quad)};
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_ov.dsl, 1, &pr}; VKCHK(vkCreatePipelineLayout(V.dev, &pl, NULL, &g_ov.layout));
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}; VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 3, 1, &ps};   // the procedural texture, a theme atlas per layout
        VKCHK(vkCreateDescriptorPool(V.dev, &pi, NULL, &g_ov.pool));
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_ov.pool, 1, &g_ov.dsl}; VKCHK(vkAllocateDescriptorSets(V.dev, &ai, &g_ov.set));
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VKCHK(vkCreateSampler(V.dev, &si, NULL, &g_ov.samp));
    }
    if (g_ov.pfmt != g_sfmt) {   // the pipeline renders into the swapchain's format (the last format's goes: swap_destroy waited for the device on every path that changes g_sfmt)
        if (g_ov.pipe) { vkDestroyPipeline(V.dev, g_ov.pipe, NULL); g_ov.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm, fm;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof overlay_vert_spv, overlay_vert_spv}; VKCHK(vkCreateShaderModule(V.dev, &vc, NULL, &vm));
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof overlay_frag_spv, overlay_frag_spv}; VKCHK(vkCreateShaderModule(V.dev, &fc, NULL, &fm));
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {1, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        if (!V.has_dynrender && g_ov.rp) { ov_fb_drop(); vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the pass follows the swapchain's format, as the pipeline does
        VkRenderPass orp = V.has_dynrender ? VK_NULL_HANDLE : ov_rp();
        if (!V.has_dynrender && !orp) { vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL); return 0; }
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, orp ? NULL : &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_ov.layout, orp};
        VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_ov.pipe);
        vk_pipeline_cache_changed();
        vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { VKRED_ONCE(92, "overlay pipeline failed: %d", r); return 0; }
        g_ov.pfmt = g_sfmt;
    }
    ov_theme_upload(cb, k, lay);
    int fo = dm_fps_opts();   // (read once: a menu press between the reads below would leave the atlas at the old size under the new key)
    if (g_ov.w != w || g_ov.h != h || g_ov.lay != lay || g_ov.fk != ov_fps_key(fo) || (g_tt[lay].ready != 1 && g_ov.cver != dm_overlay_custom_ver())) {   // (re)rasterize for this window size and layout
        g_ov.cver = dm_overlay_custom_ver();   // (and, without a theme, the player's own layout: the outlines are in the static layer)
        vkDeviceWaitIdle(V.dev);
        if (g_ov.view) { vkDestroyImageView(V.dev, g_ov.view, NULL); vkDestroyImage(V.dev, g_ov.img, NULL); vkFreeMemory(V.dev, g_ov.mem, NULL); vkDestroyBuffer(V.dev, g_ov.up, NULL); vkFreeMemory(V.dev, g_ov.upm, NULL); if (g_ov.px && g_ov.px != g_ov.map) free(g_ov.px); g_ov.px = NULL; g_ov.map = NULL; }
        g_ov.lay = lay; uint32_t sh = ov_layout_sprites(w, h); float mr[4]; ov_menu_rect((float)g_sext.width, (float)g_sext.height, mr);
        { float md = fminf(dm_is_c3() ? 0.75f : 0.5f, ((float)w - 1) / mr[2]); g_ov.pw = (uint32_t)(mr[2] * md) + 1; g_ov.ph = (uint32_t)(mr[3] * md) + 1; } if (g_ov.pw > w) g_ov.pw = w;   // (c3menu7: 0.75, for the smooth letters; half elsewhere)   (c3menu8: no wider than the raster, its height with it)
        ov_fps_dims(w, h, fo); g_ov.fk = ov_fps_key(fo);   // the counter's characters: 2.2% of the window's height, at the size chosen
        uint32_t th = h + sh + g_ov.ph + g_ov.gh;
        VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, th, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VKCHK(vkCreateImage(V.dev, &ic, NULL, &g_ov.img)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, g_ov.img, &rq);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &g_ov.mem)); VKCHK(vkBindImageMemory(V.dev, g_ov.img, g_ov.mem, 0));
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_ov.img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VKCHK(vkCreateImageView(V.dev, &vi, NULL, &g_ov.view));
        VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)w * th * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bc, NULL, &g_ov.up)); VkMemoryRequirements bq; vkGetBufferMemoryRequirements(V.dev, g_ov.up, &bq);
        VkMemoryAllocateInfo bi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, bq.size, vk_mem_type(bq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &bi, NULL, &g_ov.upm)); VKCHK(vkBindBufferMemory(V.dev, g_ov.up, g_ov.upm, 0));
        void *px; VKCHK(vkMapMemory(V.dev, g_ov.upm, 0, VK_WHOLE_SIZE, 0, &px)); g_ov.map = px;
        // The raster goes into a cacheable copy, and only a copy out of it (below) touches the mapped, write-combined buffer: rasterizing into that one cost 550 ms
        // a frame on an OPPO Pad (Android 15) when the pause menu was dragged, 4-6 ms in cacheable memory. Without the malloc the raster falls back to the mapped one
        g_ov.px = malloc((size_t)w * th * 4); if (!g_ov.px) g_ov.px = px;

        g_ov.w = w; g_ov.h = h; g_ov.sh = sh; ov_raster(g_ov.px, w, h, sh); memset(g_ov.px + (size_t)w * (h + sh) * 4, 0, (size_t)w * (g_ov.ph + g_ov.gh) * 4); ov_fps_glyphs(fo);
        VkDescriptorImageInfo ii = {g_ov.samp, g_ov.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_ov.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
        vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
        g_ov.uploaded = 0; g_ov.panel = -1;
    }
    uint32_t y0 = 0, rows = g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh;   // the rows to upload
    // A fence this device's kgsl holds for half a second would freeze the whole menu: wait one frame's worth, and when the copy out of the buffer has not run yet keep
    // the panel as it was this frame: the next redraw, 33 ms on, tries again and the change lands then
    int panel_ok = 1;
    int position = dm_menu_scroll_position(); uint64_t panel_key = ov_menu_raster_key(menu, position) ^ (uint64_t)(menu >= 0 && dm_c3_solo ? dm_c3_solo() : 0) << 24;
    if (g_ov.uploaded && menu >= 0 && panel_key != g_ov.panel) {   // only the panel, after the last copy out of the buffer has run
        VkFence f[8]; uint32_t n = 0; for (uint32_t i = 0; i < 8; i++) if (i != k) f[n++] = g_pfence[i];
        if (vkWaitForFences(V.dev, n, f, 1, 20000000ull) == VK_TIMEOUT) panel_ok = 0;
        else { y0 = g_ov.h + g_ov.sh; rows = g_ov.ph; g_ov.uploaded = 0; }
    }
    if (panel_ok && menu >= 0 && panel_key != g_ov.panel) { ov_panel(menu, position); g_ov.panel = panel_key; }
    if (!g_ov.uploaded) {
        if (g_ov.px != g_ov.map) memcpy(g_ov.map + (size_t)y0 * g_ov.w * 4, g_ov.px + (size_t)y0 * g_ov.w * 4, (size_t)rows * g_ov.w * 4);   // the raster, into the mapped buffer, only when a copy is recorded
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, y0 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_ov.img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy c = {(VkDeviceSize)y0 * g_ov.w * 4, g_ov.w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {g_ov.w, rows, 1}};
        vkCmdCopyBufferToImage(cb, g_ov.up, g_ov.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        g_ov.uploaded = 1;
    }
    return 1;
}
// ---- frame pacing on the display (VK_GOOGLE_display_timing) ----
// Without a time of its own a frame goes on screen at the first vsync after it is latched. Mario vs. Donkey Kong at 60 fps on the Legion Y700's 120 Hz panel was ready about
// 4.6 ms before that latch (SurfaceFlinger's latency: 12.9 ms from ready to shown, GPU 9.5-10.5 ms a frame), and about one frame in ten missed it by a millisecond or so: shown
// for three vsyncs, the next one for one (11 of 125 frames each way, a visible stutter; Hades II's title, ready far earlier, showed every frame for two). Each frame now gets a
// desired present time: the last one's plus the game's period, on the display's vsync grid (anchored at a past frame's actual present time), half a vsync before that vsync so
// it cannot go out early. A frame that would not be ready in time moves the cadence to the first vsync it can make (a "resync": one longer frame, and from then on a vsync of
// slack). The pause menu's redraws carry no time. DM_VK_PACE=0 (live) presents without times
static uint64_t g_refresh_ns, g_pace_target, g_pace_ideal, g_pace_anchor, g_pace_n, g_pace_resync, g_pace_slip; static uint32_t g_pace_id; static int g_pace_on = 1;
static uint64_t g_fg_cpu_present_ns;
__attribute__((weak)) uint64_t dm_display_refresh_ns(void) { return 0; }
enum framegen_outcome {
    FG_PAIR, FG_NO_REFRESH, FG_PACE_OFF, FG_HELD, FG_MOVIE, FG_QUEUED, FG_MODE_CHANGE,
    FG_WARMUP, FG_STALL, FG_BUNCHED, FG_REFRESH_LIMIT, FG_TARGET_LIMIT, FG_NO_HISTORY, FG_SETUP_FAILED, FG_PRESENT_FAILED, FG_OUTCOMES
};
typedef struct {
    uint64_t last_ns;
    double interval_ns;
    double target_credit;
    unsigned stable;
    unsigned queued_frames;
    enum framegen_outcome outcome;
} framegen_cadence;

// Base the midpoint on measured render intervals. A 50 ms input interval
// can fit two presents on a 60 Hz display by alternating one and two refreshes.
static double framegen_step(framegen_cadence *cadence, uint64_t ready_ns, uint64_t refresh_ns) {
    uint64_t last = cadence->last_ns;
    uint64_t elapsed = ready_ns > last ? ready_ns - last : 0;
    if (!last || !elapsed || elapsed > 100000000 || elapsed < cadence->interval_ns * 0.5) {
        enum framegen_outcome outcome = !last || !elapsed ? FG_WARMUP : elapsed > 100000000 ? FG_STALL : FG_BUNCHED;
        *cadence = (framegen_cadence){.last_ns = ready_ns, .outcome = outcome};
        return 0;
    }

    cadence->last_ns = ready_ns;
    if (cadence->interval_ns) cadence->interval_ns += (elapsed - cadence->interval_ns) * 0.25;
    else cadence->interval_ns = elapsed;

    double half_ns = cadence->interval_ns * 0.5;
    // Preserve history when only some intervals have room for a midpoint.
    // The pair budget below distributes those spare refresh slots across frames.
    if (!refresh_ns || cadence->interval_ns <= refresh_ns * 1.02) {
        cadence->stable = 0;
        cadence->target_credit = 0;
        cadence->outcome = refresh_ns ? FG_REFRESH_LIMIT : FG_NO_REFRESH;
        return 0;
    }
    if (cadence->stable < 4) ++cadence->stable;
    cadence->outcome = cadence->stable == 4 ? FG_PAIR : FG_WARMUP;
    return cadence->stable == 4 ? fmax(half_ns, (double)refresh_ns) / 1e9 : 0;
}

static double framegen_frame_step(framegen_cadence *cadence, uint64_t ready_ns, uint64_t refresh_ns, int queued) {
    unsigned queued_frames = ready_ns && queued ? cadence->queued_frames + 1 : 0;
    // A short backlog still gives us consecutive producer timestamps. Keep the
    // cadence but do no extra GPU work while draining. Reset on sustained backlog.
    if (queued_frames >= 3) {
        *cadence = (framegen_cadence){.queued_frames = 3, .outcome = FG_QUEUED};
        return 0;
    }
    double step = framegen_step(cadence, ready_ns, refresh_ns);
    cadence->queued_frames = queued_frames;
    return queued ? 0 : step;
}

static int framegen_output_rate(int target, uint64_t refresh_ns) {
    if (!refresh_ns) return 0;
    int refresh_fps = (int)((1000000000ull + refresh_ns / 2) / refresh_ns);
    return target && target < refresh_fps ? target : refresh_fps;
}

// A pair uses one additional frame. When a game supplies more than half of
// the desired display fps on its own, generate only the share still needed.
static int framegen_pair_budget(framegen_cadence *cadence, int fps) {
    if (!fps) return 1;
    double extra = cadence->interval_ns * fps / 1e9 - 1;
    if (extra <= 0.02) { cadence->target_credit = 0; return -1; }
    // A full pair earns and spends one frame. Keep any fraction from earlier frames.
    if (extra >= 0.98) return 1;
    cadence->target_credit += extra;
    if (cadence->target_credit < 1.0) return 0;
    cadence->target_credit -= 1.0;
    return 1;
}

static uint64_t framegen_followup_deadline(uint64_t first_present_ns, double half_period) {
    if (!first_present_ns || !(half_period > 0 && half_period <= 0.05)) return 0;
    return first_present_ns + (uint64_t)(half_period * 1e9);
}

static framegen_cadence g_fg_cadence;
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int framegen_display_clock(void) { return V.has_dtiming && g_pace_anchor && g_refresh_ns; }
static void framegen_wait_followup(double half_period) {
    uint64_t deadline = framegen_followup_deadline(g_fg_cpu_present_ns, half_period);
    g_fg_cpu_present_ns = 0;
    // Drivers without usable GOOGLE display times still get two paced FIFO presents. Never sleep with the Vulkan queue locked.
    while (deadline > mono_ns() && dm_framegen_enabled() && !dm_game_held() && dm_menu_state() < 0) {
        struct timespec t = {(time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull)};
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) != EINTR) break;
    }
}
static void pace_reset(void) {
    g_pace_target = g_pace_ideal = g_pace_anchor = g_refresh_ns = 0;
    g_fg_cadence = (framegen_cadence){0};
    g_fg_cpu_present_ns = 0;
}
static uint64_t pace_snap(uint64_t t) {   // the first vsync at or after t on the grid through the anchor
    uint64_t r = g_refresh_ns, a = g_pace_anchor;
    if (t <= a) return a - (a - t) / r * r;
    return a + (t - a + r - 1) / r * r;
}
static uint64_t g_pace_drained, g_pace_undone;   // how many times pace_drain took a refresh back, and gave one back again
// (c3pronto1) the wait given back. A long frame puts the cadence further out (pace_desired), and after a few of them every picture was ready three or four pictures before its time: it waited 110 ms for
// the screen (log 165459: from the hand-over to the screen 45 ms at first, 105-118 after the first load, for good), the queue stayed full and the game waited on it too. When each of the last pictures
// could have gone a whole refresh sooner, the cadence comes one refresh in: one picture is on the screen a refresh less, once. The least of them counts, so what the frame times' own unevenness
// needs stays. Pictures late on the screen just after it: too much, the refresh is given back and more is left from then on. DM_VK_PACE_DRAIN=0: as before
static uint64_t pace_drain(uint64_t t, uint64_t now, uint64_t lead, uint64_t last) {
    static int on = -1, n, tried; static uint64_t least, slip0, late0, keep, keep_t; if (on < 0) { const char *e = getenv("DM_VK_PACE_DRAIN"); on = !(e && !atoi(e)); }
    uint64_t r = g_refresh_ns, from = now + lead, spare = t > from ? t - from : 0;
    if (!on || !r) return t;
    if (!n || spare < least) least = spare;
    if (++n < (least > 3 * r ? 12 : 45)) return t;   // (a second and a half: one long frame in twenty is normal here)
    uint64_t late = (g_pace_slip - slip0) * 45 / (uint64_t)n, before = late0; n = 0; slip0 = g_pace_slip; late0 = late;
    // (c3coda1) late because of it only if more of them are than before: for the first minute of a run the display showed every picture a refresh after its time (log 175451), each try was given back at
    // the next look, after the second none was made any more, and the pictures waited 100-120 ms for the rest of the run. What a failed try leaves is given up again little by little too
    if (tried) { tried = 0; if (late > before + 4) { if (keep < 2 * r) keep += r; keep_t = now; g_pace_ideal += r; g_pace_undone++; late0 = before; return t + r; } }
    if (keep && now - keep_t > 10000000000ull) { keep -= keep < r / 2 ? keep : r / 2; keep_t = now; }
    if (least < r + 4000000 + keep || t - r <= last + r / 2) return t;
    g_pace_ideal -= r; g_pace_drained++; tried = 1; return t - r;
}
// (c3coda2) asking for an earlier time is not enough when the display takes one picture every two refreshes, whatever their times (log 185522: 30 s of perfect rhythm with every picture a refresh or more
// after its time, 120-147 ms from the hand-over to the screen): a picture too many in line stays there for good. Told by the pictures themselves: when even the quickest of the last 45 waited whole
// refreshes more than it needs, the game's cadence goes that much later, once, and the line is shorter. What does not help is not repeated: a minute's rest. Crysis 3 only; DM_VK_PACE_SKIP=0: off
int dm_is_c3(void) __attribute__((weak));
static _Atomic uint64_t g_pace_later; static uint64_t g_pace_skips;
uint64_t dm_pace_later_ns(void); uint64_t dm_pace_later_ns(void) { return atomic_exchange(&g_pace_later, 0); }   // hle_nvn.c, at the next present: the game's own cadence that much later, or it would catch up and fill the line again
static void pace_line(uint64_t wait, uint64_t need, uint64_t per) {
    static int on = -1, n, rest, bad; static uint64_t least, before; if (on < 0) { const char *e = getenv("DM_VK_PACE_SKIP"); on = dm_is_c3 && dm_is_c3() && !(e && !atoi(e)); }
    if (!on || (rest && rest--)) { n = 0; return; }
    if (!n || wait < least) least = wait;
    if (++n < 45) return;
    n = 0; if (before) { bad = least + g_refresh_ns / 2 > before ? bad + 1 : 0; before = 0; if (bad >= 2) { bad = 0; rest = 1800; return; } }
    uint64_t r = g_refresh_ns, more = r && least > need + 4000000 ? (least - need - 4000000) / r * r : 0; if (!more) return;   // whole refreshes, a picture at most
    if (more > per) more = per;
    atomic_store(&g_pace_later, more); g_pace_skips++; before = least; rest = 12;   // (the pictures already in line are still to be told)
    if (g_pace_skips <= 40) VKLOG("[perf] display timing: every picture waits %.0f ms at least, %.0f are enough: the game's cadence %.0f ms later, once", least / 1e6, need / 1e6, more / 1e6);
}
static uint64_t pace_desired(double period, int generated, int after_midpoint) {
    if (!V.has_dtiming || !g_swap) return 0;
    if (g_pace_n % 30 == 0) { const char *e = getenv("DM_VK_PACE"); g_pace_on = !(e && !atoi(e)); }
    if (!g_refresh_ns || g_pace_n % 120 == 0) {
        VkRefreshCycleDurationGOOGLE rc; uint64_t was = g_refresh_ns;
        if (vkGetRefreshCycleDurationGOOGLE(V.dev, g_swap, &rc) == VK_SUCCESS && rc.refreshDuration > 1000000) g_refresh_ns = rc.refreshDuration;
        // A new period restarts the cadence (a resync: one frame a vsync late). The Legion Y700 (2025) reports its 120 Hz period a few ns differently at each read, so
        // the cadence restarted every 120 presents: one frame shown for three vsyncs every 2 s in every game (Fire Emblem: Three Houses' idle title, 2.4 ms of GPU, dropped
        // 2-4 frames of 300). Under 1% the period is taken without a restart; a real mode change (60 / 90 / 120 Hz) still restarts it
        uint64_t dif = g_refresh_ns > was ? g_refresh_ns - was : was - g_refresh_ns;
        if (g_refresh_ns && g_refresh_ns != was && (!was || dif * 100 >= was)) { VKLOG("[perf] display timing: refresh %.3f ms", g_refresh_ns / 1e6); g_pace_target = 0; }
    }
    // DM_VK_PACE_LOG=1 (live): per 600 frames, the measured lead (each frame's earliest possible present time after its present call) and the driver's present margin,
    // and each resync with the predicted shortfall
    static uint64_t call_ns[64]; static uint32_t call_id[64]; static double lead_min = 1e9, lead_max, marg_min = 1e9, lead_sum; static int lead_n;
    int plog = 0; { const char *e = getenv("DM_VK_PACE_LOG"); plog = e && atoi(e); }
    VkPastPresentationTimingGOOGLE pt[16]; uint32_t np = 16;
    if (vkGetPastPresentationTimingGOOGLE(V.dev, g_swap, &np, pt) >= 0)
        for (uint32_t i = 0; i < np; i++) {
            if (plog && call_id[pt[i].presentID % 64] == pt[i].presentID && pt[i].earliestPresentTime) {
                double l = ((double)pt[i].earliestPresentTime - (double)call_ns[pt[i].presentID % 64]) / 1e6, m = pt[i].presentMargin / 1e6;
                if (l < lead_min) lead_min = l; if (l > lead_max) lead_max = l; if (m < marg_min) marg_min = m; lead_sum += l; lead_n++;
            }
            present_time_record(pt[i].presentID, pt[i].actualPresentTime);
            if (call_id[pt[i].presentID % 64] == pt[i].presentID && pt[i].actualPresentTime > call_ns[pt[i].presentID % 64] && period > 0) {
                double vk_gpu_ms_recent(void); double g = vk_gpu_ms_recent(); pace_line(pt[i].actualPresentTime - call_ns[pt[i].presentID % 64], (uint64_t)((g > 4 ? g : 4) * 1e6) + 3000000 + 2 * g_refresh_ns, (uint64_t)(period * 1e9)); }
            if (pt[i].actualPresentTime > g_pace_anchor) g_pace_anchor = pt[i].actualPresentTime;
            if (pt[i].desiredPresentTime && pt[i].actualPresentTime > pt[i].desiredPresentTime + g_refresh_ns) g_pace_slip++;   // went out a vsync or more after its own
        }
    g_pace_n++;
    if (plog && g_pace_n % 600 == 0 && lead_n) {
        VKLOG("[perf] pace log: lead from the present call to the earliest present min %.2f / mean %.2f / max %.2f ms, present margin min %.2f ms (%d frames); refresh %.3f ms",
              lead_min, lead_sum / lead_n, lead_max, marg_min, lead_n, g_refresh_ns / 1e6);
        lead_min = marg_min = 1e9; lead_max = lead_sum = 0; lead_n = 0;
    }
    call_ns[g_pace_id % 64] = mono_ns(); call_id[g_pace_id % 64] = g_pace_id;   // this frame's present ID (the caller takes it first)
    if (g_pace_n % 600 == 0) VKLOG("[perf] display timing: %llu frames, %llu resyncs, %llu shown a vsync or more after their time (cumulative)%s",
                                   (unsigned long long)g_pace_n, (unsigned long long)g_pace_resync, (unsigned long long)g_pace_slip, g_pace_on ? "" : "; off (DM_VK_PACE=0)");
    if (g_pace_n % 600 == 0 && g_pace_drained) VKLOG("[perf] display timing: %llu refreshes of waiting taken back, %llu given back (cumulative)", (unsigned long long)g_pace_drained, (unsigned long long)g_pace_undone);
    if (!g_pace_on || !g_refresh_ns || !g_pace_anchor || period <= 0) { g_pace_target = 0; return 0; }
    // The earliest vsync this frame can make: its GPU work (submitted just before), the blit, then the latch a vsync before it is shown. When the cadence's next vsync is
    // earlier, the cadence restarts half a vsync further out than that, so the next frames have room for the jitter: restarting at the earliest itself made 31 long frames
    // in 4,200 (5 shown late), and going on until the target was under a vsync away made 54 in 3,600 go out late
    double vk_gpu_ms_recent(void); double g = vk_gpu_ms_recent(); uint64_t gpu = (uint64_t)((g > 4 ? g : 4) * 1e6) + 3000000;
    // The cadence advances unsnapped (g_pace_ideal) and only the frame's vsync is snapped: snapping each target and adding the period to it lost the fraction,
    // so a period that is not a whole number of vsyncs always rounded up (40 fps on a 60 Hz panel: 25 ms came out as 2 vsyncs every frame, 30 fps, on a Retroid Pocket 5)
    uint64_t now = mono_ns(), t = 0, was_t = g_pace_target;
    uint64_t per = (uint64_t)(period * 1e9);
    { uint64_t k = (per + g_refresh_ns / 2) / g_refresh_ns, whole = k * g_refresh_ns, dif = whole > per ? whole - per : per - whole; if (k && dif * 300 < per) per = whole; }   // (c3passo1) already whole refreshes, but for the last digits
    if (g_pace_target) { g_pace_ideal += per; t = pace_snap(g_pace_ideal - g_refresh_ns / 2); }
    // A pair can occupy two FIFO slots. Schedule it with at most two refreshes
    // of lead. The second frame follows the first without reserving GPU time again.
    uint64_t lead = gpu + g_refresh_ns;
    if (generated && lead > 2 * g_refresh_ns) lead = 2 * g_refresh_ns;
    if (after_midpoint) lead = 0;
    if (t < now + lead) {
        if (g_pace_target) {
            g_pace_resync++;
            if (plog) VKLOG("[perf] pace log: resync, predicted %.2f ms short (GPU estimate %.2f ms)", ((double)(now + lead) - (double)t) / 1e6, gpu / 1e6);
        }
        t = pace_snap(now + lead + g_refresh_ns / 2);
        g_pace_ideal = t;
    }
    else if (was_t && !generated && !after_midpoint) t = pace_drain(t, now, lead, was_t);
    g_pace_target = t;
    return t - g_refresh_ns / 2;
}
// ---- super resolution (the pause menu's Super resolution, settings.txt sr): the game's picture goes into the window's larger picture rectangle through
// SGSR 1.0's edge-direction filter (dm/android/shaders/sr.frag: one pass, its 12 taps as four textureGather reads, upscale and sharpening together)
// instead of the hardware blit, which only bilinearly enlarges. It is one draw in the present's own submission, into the swapchain image (or the
// pre-rotated copy) and with no intermediate image: nothing of the game's picture is written to memory and read back. The overlay draws in the same
// rendering scope after it. The output goes through the tap filter in linear light for an sRGB window texture. At Sharpness 0 the final sharpening
// step stays inside the texels' own range (minY..maxY), so a bright edge has no halo in either encoding; higher Sharpness raises its multiplier
// (2.0 to 8.0) and lets it pass that range by up to 35 percent ----
static struct { VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set[8]; VkSampler samp; VkPipeline pipe; VkFormat pfmt; } g_sr;
static int g_sr_dead;   // a device that refused the objects once is not asked again: the blit presents every frame
typedef struct { float vp[4], dst[4], uv[4], flip, sharp; } sr_push;   // sr.vert, sr.frag: the image's texel size and size, the picture rectangle in clip space, its rectangle in the image (fractions), the image's row order
static int sr_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("DM_VK_SR"); env = e ? atoi(e) != 0 : -1; }   // DM_VK_SR=0/1: over the menu, for a device loop (read once)
    return env < 0 ? dm_overlay_sr() : env;
}
static int sr_sharp(void) {   // the pause menu's Sharpness, percent (settings.txt sharpness=); DM_VK_SR_SHARP overrides it for a run
    const char *e = getenv("DM_VK_SR_SHARP");
    int v = e ? atoi(e) : dm_overlay_sharp();
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
static int sr_ready(uint32_t k, vkimg_t *im, VkImageView midpoint_view) {   // the pipeline and present slot k's descriptor set; 0: the blit draws this frame instead
    if (g_sr_dead) return 0;
    if (!g_sr.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(sr_push)};
        // LINEAR with CLAMP_TO_EDGE: the base sample sits on the four texels its coordinate snaps to (a light prefilter, and never a mid-texel
        // sample), and the edge taps repeat the picture's last row or column at its border
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 8, 1, &ps};
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_sr.dsl);
        if (!r) { VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_sr.dsl, 1, &pr}; r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_sr.layout); }
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_sr.samp);
        if (!r) r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g_sr.pool);
        if (!r) { VkDescriptorSetLayout l[8] = {g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl};
                  VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_sr.pool, 8, l}; r = vkAllocateDescriptorSets(V.dev, &ai, g_sr.set); }
        if (r) { g_sr_dead = 1; VKRED_ONCE(113, "super resolution: descriptor set, layout, sampler or pool: %d; the blit scales the picture", r); return 0; }
    }
    if (g_sr.pfmt != g_sfmt) {   // the pipeline renders into the swapchain's (or the rotated copy's) format
        if (g_sr.pipe) { vkDestroyPipeline(V.dev, g_sr.pipe, NULL); g_sr.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof sr_vert_spv, sr_vert_spv};
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof sr_frag_spv, sr_frag_spv};
        VkResult r = vkCreateShaderModule(V.dev, &vc, NULL, &vm); if (!r) r = vkCreateShaderModule(V.dev, &fc, NULL, &fm);
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};   // opaque: the cleared borders stay, the picture replaces its rectangle
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_sr.layout, VK_NULL_HANDLE};
        if (!r) r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_sr.pipe);
        vk_pipeline_cache_changed();
        if (vm) vkDestroyShaderModule(V.dev, vm, NULL); if (fm) vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { g_sr_dead = 1; g_sr.pipe = VK_NULL_HANDLE; VKRED_ONCE(114, "super resolution: pipeline for format %d: %d; the blit scales the picture", g_sfmt, r); return 0; }
        g_sr.pfmt = g_sfmt;
    }
    // the view lives with the image (img_drop frees it), so a recycled window texture's handle can never be sampled through an older image's view
    if (!im->full) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->img, VK_IMAGE_VIEW_TYPE_2D, im->fmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->levels, 0, 1}};
        if (vkCreateImageView(V.dev, &vi, NULL, &im->full)) { im->full = VK_NULL_HANDLE; VKRED_ONCE(115, "super resolution: a view of the %ux%u picture: the blit scales it", im->w, im->h); return 0; }
    }
    VkDescriptorImageInfo ii = {g_sr.samp, midpoint_view ? midpoint_view : im->full, VK_IMAGE_LAYOUT_GENERAL};   // version 1 keeps every image in GENERAL
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_sr.set[k], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);   // this slot's fence was just waited, so its previous descriptor is no longer in use
    return 1;
}
// The menu UI's submit-lock callbacks (menu/dmui.c → the Vulkan backend's own submits): the game's
// render threads and the backend's font uploads share one queue under this mutex.
static void ov_dmui_qlock(void) { extern pthread_mutex_t g_vk_queue_mu; pthread_mutex_lock(&g_vk_queue_mu); }
static void ov_dmui_qunlock(void) { extern pthread_mutex_t g_vk_queue_mu; pthread_mutex_unlock(&g_vk_queue_mu); }
// The caller submits the real frame separately after a successful midpoint.
// A redraw never feeds frame history.
enum { PRESENT_REAL, PRESENT_CAPTURE, PRESENT_AFTER_MIDPOINT, PRESENT_HISTORY };
enum present_result { PRESENT_FAILED, PRESENT_SUBMITTED, PRESENT_GENERATED, PRESENT_NO_HISTORY, PRESENT_SETUP_FAILED };
static enum present_result present_window(vkimg_t *im, const int crop[4], double period, uint64_t ticket, int mode) {   // period: the game's frame period (s); < 0 for a redraw (ticket 0)
    if (mode == PRESENT_AFTER_MIDPOINT && !framegen_display_clock()) framegen_wait_followup(period);
    uint32_t k = g_pi++ % 8;
    // A redraw is not worth a freeze: this device's kgsl or compositor can hold a fence or a buffer for half a second, and waiting it out stalls the whole menu. Wait
    // 30 ms at most and give the frame up; the next redraw, 33 ms on, tries again with the newest state. Game frames still wait without a bound
    uint64_t wt = period < 0 ? 30000000ull : UINT64_MAX;
    if (vkWaitForFences(V.dev, 1, &g_pfence[k], 1, wt) == VK_TIMEOUT) return PRESENT_FAILED;
    VkFormat want = im->fmt == VK_FORMAT_R8G8B8A8_SRGB || im->fmt == VK_FORMAT_B8G8R8A8_SRGB || im->fmt == VK_FORMAT_A8B8G8R8_SRGB_PACK32 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    if (want != g_want) { g_want = want; swap_destroy(); if (!swap_make()) return PRESENT_FAILED; }
    uint32_t idx; VkResult r = vkAcquireNextImageKHR(V.dev, g_swap, wt, g_acq[k], VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { swap_destroy(); if (!swap_make()) return PRESENT_FAILED; r = vkAcquireNextImageKHR(V.dev, g_swap, wt, g_acq[k], VK_NULL_HANDLE, &idx); }
    if (r == VK_TIMEOUT) return PRESENT_FAILED;
    if (r < 0) { vk_lsfg_forget(); VKRED_ONCE(90, "vkAcquireNextImageKHR: %d", r); return PRESENT_FAILED; }
    int cx = crop ? crop[0] : 0, cy = crop ? crop[1] : 0, cw = crop && crop[2] ? crop[2] : (int)im->w, ch = crop && crop[3] ? crop[3] : (int)im->h;
    VkOffset3D offsets[2] = {{cx, cy, 0}, {cx + cw, cy + ch, 1}};
    if (vk_window_bottom_up()) { offsets[0].y = cy + ch; offsets[1].y = cy; }   // the window image is stored bottom-up (gfx_vk_exec.c)
    int wants_history = mode == PRESENT_CAPTURE || mode == PRESENT_HISTORY;
    int capture = wants_history && vk_lsfg_prepare((VkExtent2D){(uint32_t)cw, (uint32_t)ch}, offsets);
    int generated = mode == PRESENT_CAPTURE && capture && vk_lsfg_has_history();
    vkResetFences(V.dev, 1, &g_pfence[k]);
    int turned = g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // composed into g_rot.img, then copied turned into the swapchain image
    VkImage tgt = turned ? g_rot.img : g_simg[idx]; VkImageView tview = turned ? g_rot.view : g_sview[idx];
    VkCommandBuffer cb = g_pcb[k];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(cb, &bi);
    vk_img_barrier_all(cb);   // after everything submitted before on this queue
    if (im->layout == VK_IMAGE_LAYOUT_UNDEFINED) { barrier(cb, im->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); im->layout = VK_IMAGE_LAYOUT_GENERAL; }   // an imported frame buffer, first shown (gl_android.c)
    VkImage source = im->img;
    VkImageView midpoint_view = VK_NULL_HANDLE;
    if (capture) {
        VkImage midpoint = vk_lsfg_record(cb, source, generated, &midpoint_view);
        if (generated) {
            source = midpoint;
            offsets[0] = (VkOffset3D){0, 0, 0};
            offsets[1] = (VkOffset3D){cw, ch, 1};
            period *= 0.5;
            ticket = 0;   // only the original frame feeds the game's pacing statistics
        }
    }
    int stretch = dm_overlay_stretch() != 0;   // the pause menu's Fill screen row (settings.txt stretch=), with env.txt's DM_VK_STRETCH as the default until chosen
    int dw, dh, dx, dy; double s;
    if (stretch && dm_c3_exported && dm_c3_exported() && dm_external_active()) {   // (c3forma1) a TV plugged in while the game runs in 20:9: the picture whole, bars above and below, not squeezed
        double r = 20.0 / 9.0; dw = (int)g_sext.width; dh = (int)(dw / r); if (dh > (int)g_sext.height) { dh = (int)g_sext.height; dw = (int)(dh * r); } dx = ((int)g_sext.width - dw) / 2; dy = ((int)g_sext.height - dh) / 2; }
    else if (stretch) { dw = g_sext.width; dh = g_sext.height; dx = dy = 0; }   // the picture fills the window, aspect ignored
    else { s = fmin((double)g_sext.width / cw, (double)g_sext.height / ch); dw = (int)(cw * s), dh = (int)(ch * s), dx = ((int)g_sext.width - dw) / 2, dy = ((int)g_sext.height - dh) / 2;
        int ca = dm_c3_aspect ? dm_c3_aspect() : 0;   // nx2arm-c3: 16:9 / 16:10 chosen on the start page, or in the exported game's menu: the box has that shape (the game's own targets are 16:10 whatever it draws)
        if (ca) { double r = ca == 1 ? 16.0 / 9.0 : 1.6; dh = (int)g_sext.height; dw = (int)(dh * r); if (dw > (int)g_sext.width) { dw = (int)g_sext.width; dh = (int)(dw / r); }
                  dx = ((int)g_sext.width - dw) / 2; dy = ((int)g_sext.height - dh) / 2; } }
    { float y0, bh; if (!stretch && dm_overlay_visible() == 1 && ov_band((float)g_sext.width, (float)g_sext.height, &y0, &bh)) {   // the picture across the top, the gamepad under it (ov_band: never on an external display, whose gamepad stays on the phone)
          s = fmin((double)g_sext.width / cw, (double)y0 / ch); dw = (int)(cw * s); dh = (int)(ch * s); dx = ((int)g_sext.width - dw) / 2; dy = ((int)y0 - dh) / 2; } }
    if (g_c3_logo_w && crop && cw * 5 / 4 >= g_c3_logo_w - 4 && cw < g_c3_logo_w) {   // (c3loghi1) the logos' part of the picture, its shape kept, in the middle
        if (!stretch) { s = fmin((double)g_sext.width / g_c3_logo_w, (double)g_sext.height / ch); dw = (int)(g_c3_logo_w * s); dh = (int)(ch * s); dy = ((int)g_sext.height - dh) / 2; }
        dw = (int)((double)dw * cw / g_c3_logo_w); dx = ((int)g_sext.width - dw) / 2; }
    vk_pic_set((float)dx / g_sext.width, (float)dy / g_sext.height, (float)dw / g_sext.width, (float)dh / g_sext.height);
    if (dh > 0) atomic_store(&g_c3_pic_aspect, (int)(dw * 10000.0 / dh));
    int external = dm_external_active();
    int ovm = external ? 0 : dm_overlay_visible(), menu = external ? -1 : dm_menu_state(), fps = dm_overlay_fps();
    int ui = dmui_wants_frame ? dmui_wants_frame() : 0;   // the shared menu's pixels are wanted this frame (menu open)
    if (ui && dmui_vk_ensure) {   // once, lazily: the backend forms on this thread (the context's owner); its own submits take the queue mutex
        dmui_vk_info ii = {};
        ii.instance = (void *)V.inst; ii.physical_device = (void *)V.pd; ii.device = (void *)V.dev;
        ii.queue = (void *)V.q; ii.queue_family = V.qf; ii.pipeline_cache = (void *)V.pcache;
        ii.gipa = (void *)vk_gipa(); ii.api_version = V.props.apiVersion; ii.image_count = g_nsimg ? g_nsimg : 3;
        ii.use_dynamic_rendering = V.has_dynrender; ii.color_format = g_sfmt;
        ii.render_pass = V.has_dynrender ? NULL : ov_rp();
        ii.submit_lock = ov_dmui_qlock; ii.submit_unlock = ov_dmui_qunlock;
        ii.font_size_px = 22.0f;
        dmui_vk_ensure(&ii);
    }
    atomic_store_explicit(&g_fg_on, fps && (fpso_rows(dm_fps_opts()) & FPSO_GRAPH), memory_order_relaxed);
    // the panel's raster is uploaded before the target's rendering scope starts, so the overlay can draw inside it
    int ovon = (ovm || menu >= 0 || fps || ui) && overlay_ready(cb, k, menu) && (V.has_dynrender || ov_fb(idx));
    // a picture that grows by at least a sixteenth goes through SGSR 1.0; one that shrinks or fits stays with the blit (the same cost, no filter)
    int sr = sr_on() && dw * 16 >= cw * 17 && V.has_dynrender && im->samples == 1 && im->layers == 1 && im->d == 1 && sr_ready(k, im, midpoint_view);
    static int sr_was = -1, sr_ws = -1, sr_lw, sr_lh, sr_ldw, sr_ldh;   // the log follows the switch, a new picture size and a new sharpness, not every frame
    int sh = sr ? sr_sharp() : 0;
    if (sr && (sr_was != 1 || sr_lw != cw || sr_lh != ch || sr_ldw != dw || sr_ldh != dh || sr_ws != sh))
        VKLOG("[perf] super resolution on: SGSR 1.0 (edge direction) %dx%d into %dx%d, sharpness %d%%", cw, ch, dw, dh, sh);
    else if (!sr && sr_was == 1) VKLOG("[perf] super resolution off: the blit scales the picture");
    sr_was = sr; sr_lw = cw; sr_lh = ch; sr_ldw = dw; sr_ldh = dh; sr_ws = sh;
    VkImageLayout lay;
    if (sr) {
        // One rendering scope for the upscale and the overlay: dynamic rendering needs no render pass, and the game's picture is read (12 taps) and
        // written once. The clear makes the letterbox black before the picture's rectangle is drawn over it
        VkClearValue black = {{{0, 0, 0, 1}}};
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, tview, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, black};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_sext}, 1, 0, 1, &ca, NULL, NULL};
        barrier(cb, tgt, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        vkCmdBeginRendering(cb, &ri);
        VkViewport vp = {0, 0, (float)g_sext.width, (float)g_sext.height, 0, 1}; VkRect2D sc = {{0, 0}, g_sext};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        // LSFG has already cropped and oriented the midpoint during capture.
        float src_w = generated ? (float)cw : (float)im->w;
        float src_h = generated ? (float)ch : (float)im->h;
        int src_x = generated ? 0 : cx, src_y = generated ? 0 : cy;
        sr_push pc = {{1.0f / src_w, 1.0f / src_h, src_w, src_h},
                      {(float)dx * 2 / g_sext.width - 1, (float)dy * 2 / g_sext.height - 1, (float)(dx + dw) * 2 / g_sext.width - 1, (float)(dy + dh) * 2 / g_sext.height - 1},
                      {src_x / src_w, src_y / src_h, (src_x + cw) / src_w, (src_y + ch) / src_h},
                      offsets[0].y > offsets[1].y ? 1.0f : 0.0f, (float)sh / 100.0f};
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.layout, 0, 1, &g_sr.set[k], 0, NULL);
        vkCmdPushConstants(cb, g_sr.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(cb, 6, 1, 0, 0);   // the picture's two triangles (sr.vert)
        if (ovon && menu < 0 && !ui && ovm && c3map_on() && dm_c3_ctx_mask() == ~0u) {   // nx2arm-c3 (c3mapa1): the minimap as a round window (the same pipeline, strips as wide as the circle's chord)
            const float Wf = (float)g_sext.width, Hf = (float)g_sext.height, scx = g_c3map_src[0] * Wf, scy = g_c3map_src[1] * Hf, srr = g_c3map_src[2] * Hf;
            const float dcx = g_c3map_dst[0] * Wf, dcy = g_c3map_dst[1] * Hf, drr = g_c3map_dst[2] * Hf;
            const int flipv = offsets[0].y > offsets[1].y, NS = 56;
            for (int i = 0; i < NS; i++) {
                float t0 = -1.0f + 2.0f * (float)i / NS, t1 = -1.0f + 2.0f * (float)(i + 1) / NS, tm = 0.5f * (t0 + t1), wq = sqrtf(fmaxf(0.0f, 1.0f - tm * tm));
                float x0 = dcx - drr * wq, x1 = dcx + drr * wq, y0 = dcy + drr * t0, y1 = dcy + drr * t1;
                float sx0 = scx - srr * wq, sx1 = scx + srr * wq, sy0 = scy + srr * t0, sy1 = scy + srr * t1;
                float pu0 = (sx0 - (float)dx) / (float)dw, pu1 = (sx1 - (float)dx) / (float)dw, pv0 = (sy0 - (float)dy) / (float)dh, pv1 = (sy1 - (float)dy) / (float)dh;
                float u0 = ((float)src_x + pu0 * (float)cw) / src_w, u1 = ((float)src_x + pu1 * (float)cw) / src_w;
                float a0 = ((float)src_y + (flipv ? 1.0f - pv0 : pv0) * (float)ch) / src_h, a1 = ((float)src_y + (flipv ? 1.0f - pv1 : pv1) * (float)ch) / src_h;
                sr_push mp = {{1.0f / src_w, 0.35f / src_h, src_w, src_h},   // (the vertical step is small: a strip is only a couple of texels tall, and the filter's edge margins must not cross)
                              {x0 * 2 / Wf - 1, y0 * 2 / Hf - 1, x1 * 2 / Wf - 1, y1 * 2 / Hf - 1},
                              {u0, flipv ? a1 : a0, u1, flipv ? a0 : a1}, flipv ? 1.0f : 0.0f, 0.0f};
                vkCmdPushConstants(cb, g_sr.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof mp, &mp);
                vkCmdDraw(cb, 6, 1, 0, 0);
            }
        }
        if (ovon) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
            ov_render(cb, ovm, menu, fps);
        }
        if (ui && dmui_frame) dmui_frame(cb, (float)g_sext.width, (float)g_sext.height);   // the shared menu, in this scope, after the picture
        vkCmdEndRendering(cb);
        lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else {
        barrier(cb, tgt, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue black = {{0, 0, 0, 1}};
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
        VkMemoryBarrier clear = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &clear, 0, NULL, 0, NULL);
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {offsets[0], offsets[1]}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{dx, dy, 0}, {dx + dw, dy + dh, 1}}};
        vkCmdBlitImage(cb, source, VK_IMAGE_LAYOUT_GENERAL, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
        lay = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (ovon) {
            barrier(cb, tgt, lay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, tview, lay, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_sext}, 1, 0, 1, &ca, NULL, NULL};
            VkFramebuffer ofb = V.has_dynrender ? VK_NULL_HANDLE : ov_fb(idx);
            if (V.has_dynrender) vkCmdBeginRendering(cb, &ri);
            else { VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g_ov.rp, ofb, {{0, 0}, g_sext}, 0, NULL};
                   vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE); }
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
            VkViewport vp = {0, 0, (float)g_sext.width, (float)g_sext.height, 0, 1}; VkRect2D sc = {{0, 0}, g_sext};
            vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
            ov_render(cb, ovm, menu, fps);
            if (ui && dmui_frame) dmui_frame(cb, (float)g_sext.width, (float)g_sext.height);   // the shared menu (both rendering forms: dynamic here or the render pass above)
            if (V.has_dynrender) vkCmdEndRendering(cb); else vkCmdEndRenderPass(cb);
        }
    }
    if (turned) {
        barrier(cb, g_rot.img, lay, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ra = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, g_sview[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo rri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_next}, 1, 0, 1, &ra, NULL, NULL};
        vkCmdBeginRendering(cb, &rri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.layout, 0, 1, &g_rot.set, 0, NULL);
        VkViewport vp = {0, 0, (float)g_next.width, (float)g_next.height, 0, 1}; VkRect2D sc = {{0, 0}, g_next};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        // Where each point (u, v) of the panel's image reads the window's picture: the turn the compositor would have made, a quarter turn clockwise for
        // ROTATE_90 (u, v) -> (v, 1 - u), anticlockwise for ROTATE_270 (u, v) -> (1 - v, u)
        static const float cw[6] = {0, 1, -1, 0, 0, 1}, ccw[6] = {0, -1, 1, 0, 1, 0};
        vkCmdPushConstants(cb, g_rot.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof cw, g_pre == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? cw : ccw);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else barrier(cb, g_simg[idx], lay, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkEndCommandBuffer(cb);
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &g_acq[k], &ws, 1, &cb, 1, &g_done_sem[idx]};
    pthread_mutex_lock(&g_vk_queue_mu);
    r = vkQueueSubmit(V.q, 1, &si, g_pfence[k]);
    if (r) { pthread_mutex_unlock(&g_vk_queue_mu); vk_lsfg_forget(); VKRED_ONCE(91, "present submit failed (%d)", r); return 0; }
    if (capture) vk_lsfg_submitted();
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &g_done_sem[idx], 1, &g_swap, &idx, NULL};
    uint32_t pid = ++g_pace_id;
    VkPresentTimeGOOGLE ptm = {pid, period >= 0 ? pace_desired(period, generated, mode == PRESENT_AFTER_MIDPOINT) : 0};
    VkPresentTimesInfoGOOGLE pti = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, NULL, 1, &ptm};
    if (V.has_dtiming) pi.pNext = &pti;
    r = vkQueuePresentKHR(V.q, &pi);
#ifdef DM_LINUX
    if (r >= VK_SUCCESS) atomic_fetch_add(&g_obs_pres, 1);   // DM_OBSERVE=1 (linux/observe.c): frames actually handed to the present
#endif
    if (V.has_dtiming && r >= 0) present_time_map(ptm.presentID, ticket, generated);
    pthread_mutex_unlock(&g_vk_queue_mu);
    if (r >= 0) {
        if (generated) ++g_generated_presented; else if (ticket) ++g_real_presented;
        if (generated && !framegen_display_clock()) g_fg_cpu_present_ns = mono_ns();
    }
    if (r < 0) {
        vk_lsfg_forget();
        if (generated) { g_pace_target = 0; g_pace_ideal = 0; }
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) swap_destroy();
    else if (r == VK_SUBOPTIMAL_KHR && g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {   // the device turned over (ROTATE_90 <-> ROTATE_270): a swapchain for the new turn
        VkSurfaceCapabilitiesKHR c; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &c);
        if ((c.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) != (VkSurfaceTransformFlagsKHR)g_pre) swap_destroy();
    }
    if (r < 0) return PRESENT_FAILED;
    if (generated) return PRESENT_GENERATED;
    if (wants_history && !capture) return PRESENT_SETUP_FAILED;
    if (mode == PRESENT_CAPTURE) return PRESENT_NO_HISTORY;
    return PRESENT_SUBMITTED;
}
// headless frame shots
static int shot_wanted(uint64_t n) {
    static uint64_t until; const char *k = getenv("DM_VK_SHOTS");   // a DM_CTL "env DM_VK_SHOTS=N" line: each of the next N presents (a transition caught frame by frame)
    if (k && atoi(k) > 0) { until = n + (uint64_t)atoi(k); setenv("DM_VK_SHOTS", "0", 1); VKLOG("frame shots: presents %llu to %llu", (unsigned long long)n, (unsigned long long)until - 1); }
    if (n < until) return 1;
    static const char *e; static int init; if (!init) { init = 1; e = getenv("DM_VK_SHOT"); }
    if (!e) return 0;
    for (const char *p = e; *p;) { char *end; unsigned long long v = strtoull(p, &end, 10); if (end == p) break; if (v == n) return 1; p = *end == ',' ? end + 1 : end; }
    return 0;
}
static void shot(vkimg_t *im, uint64_t n) {
    void mtl_sub_begin(void); uint64_t mtl_sub_commit(void); int mtl_wait(uint64_t, uint64_t);
    uint32_t w = im->w, h = im->h; VkBuffer sb; VkDeviceSize so;
    mtl_sub_begin();
    uint8_t *p = vk_scratch((VkDeviceSize)w * h * 4, 16, &sb, &so);
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    VkBufferImageCopy c = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &c);
    mtl_wait(mtl_sub_commit(), ~0ull);
    const char *dir = getenv("DM_VK_SHOT_DIR"); if (!dir) dir = getenv("DM_ROOT"); if (!dir) dir = ".";
    char path[1024]; snprintf(path, sizeof path, "%s/frame_%06llu.ppm", dir, (unsigned long long)n);
    FILE *f = fopen(path, "wb");
    if (!f) { VKLOG("[RED] cannot write %s", path); return; }
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    int bgra = im->fmt == VK_FORMAT_B8G8R8A8_UNORM || im->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    uint8_t *row = malloc((size_t)w * 3);
    for (uint32_t y = 0; y < h; y++) { const uint8_t *s = p + (size_t)y * w * 4; for (uint32_t x = 0; x < w; x++) { row[3 * x] = s[4 * x + (bgra ? 2 : 0)]; row[3 * x + 1] = s[4 * x + 1]; row[3 * x + 2] = s[4 * x + (bgra ? 0 : 2)]; } fwrite(row, 1, (size_t)w * 3, f); }
    free(row); fclose(f);
    VKLOG("frame %llu written to %s (%ux%u)", (unsigned long long)n, path, w, h);
}
// nx2arm-c3 (black flashes): the frame the game hands over, read back (as shot() does) and measured: the light of a 48x27 grid of its pixels and of 3x3 zones,
// so a black frame shows whether the game's own picture is black (and where) or the picture is fine and the black comes after. DM_C3_BLACKCHK=0: off.
// A line [c3black] for a frame much darker than the ones before it (and the two after it), a line [c3luma] every 150 frames
int c3_fade_want(void) __attribute__((weak)); void c3_fade_present(uint64_t n, double light) __attribute__((weak)); void c3_fade_measure(void) __attribute__((weak)); int c3_fade_hide(void) __attribute__((weak)); static double g_c3_light = -1;   // DM_C3_FADELOG (gfx_vk_c3_fade.inc; weak: a patch may carry this file alone)
static void c3_black_check(vkimg_t *im, uint64_t n) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_BLACKCHK"); on = e && atoi(e) > 0; }   // (off unless DM_C3_BLACKCHK=1: it waits for the GPU every frame)
    g_c3_light = -1;
    if ((!on && !(c3_fade_want && c3_fade_want())) || im->samples != 1 || im->d != 1) return;
    if (im->fmt != VK_FORMAT_R8G8B8A8_UNORM && im->fmt != VK_FORMAT_R8G8B8A8_SRGB && im->fmt != VK_FORMAT_B8G8R8A8_UNORM && im->fmt != VK_FORMAT_B8G8R8A8_SRGB && im->fmt != VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
        static int said; if (!said++) VKLOG("[c3black] the presented image's format %d is not read (8-bit RGBA only)", im->fmt); return; }
    void mtl_sub_begin(void); uint64_t mtl_sub_commit(void); int mtl_wait(uint64_t, uint64_t);
    uint32_t w = im->w, h = im->h; VkBuffer sb; VkDeviceSize so;
    mtl_sub_begin();
    uint8_t *p = vk_scratch((VkDeviceSize)w * h * 4, 16, &sb, &so);
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    VkBufferImageCopy c = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &c);
    mtl_wait(mtl_sub_commit(), ~0ull); if (c3_fade_measure) c3_fade_measure();
    int a2 = im->fmt == VK_FORMAT_A2B10G10R10_UNORM_PACK32; double z[9] = {0}; int zn[9] = {0}; double all = 0; int dark = 0, cnt = 0;
    for (int gy = 0; gy < 27; gy++) for (int gx = 0; gx < 48; gx++) {
        uint32_t x = (uint32_t)((gx + 0.5) * w / 48), y = (uint32_t)((gy + 0.5) * h / 27); const uint8_t *q = p + ((size_t)y * w + x) * 4; double l;
        if (a2) { uint32_t v; memcpy(&v, q, 4); l = ((v & 1023) + ((v >> 10) & 1023) * 2 + ((v >> 20) & 1023)) / 4.0 / 4.0; }
        else l = (q[0] + 2.0 * q[1] + q[2]) / 4.0;
        all += l; cnt++; if (l < 6) dark++;
        int k = (gy * 3 / 27) * 3 + gx * 3 / 48; z[k] += l; zn[k]++;
    }
    all /= cnt; g_c3_light = all; for (int k = 0; k < 9; k++) z[k] /= zn[k] ? zn[k] : 1;
    static double hist[4]; static uint64_t hn; static int lines;
    double before = hn >= 3 ? (hist[(hn - 1) % 4] + hist[(hn - 2) % 4] + hist[(hn - 3) % 4]) / 3 : all;
    if (hn >= 3 && before > 12 && all < before * 0.35 && lines < 1200) { lines++;
        VKLOG("[c3black] present %llu: light %.1f (the 3 before %.1f), dark %d%% of the picture; zones top %.0f %.0f %.0f / middle %.0f %.0f %.0f / bottom %.0f %.0f %.0f; image %ux%u fmt %d",
              (unsigned long long)n, all, before, dark * 100 / cnt, z[0], z[1], z[2], z[3], z[4], z[5], z[6], z[7], z[8], w, h, im->fmt); }
    hist[hn % 4] = all; hn++;
    static double sum; static int sn; sum += all; sn++;
    if (sn == 150) { VKLOG("[c3luma] up to present %llu: average light %.1f (this one %.1f, dark %d%%)", (unsigned long long)n, sum / sn, all, dark * 100 / cnt); sum = 0; sn = 0; }
}
static pthread_mutex_t g_present_mu = PTHREAD_MUTEX_INITIALIZER;   // the swapchain against the window going away (vk_window_lost, on the main thread)
void vk_window_lost(void) { pthread_mutex_lock(&g_present_mu); swap_destroy(); g_win = NULL; dm_perf_framegen_rate(0); pthread_mutex_unlock(&g_present_mu); }

// Vote for a shorter display period immediately. Wait for a longer one to hold
// for 60 frames to avoid switching the display mode on a transient slowdown.
static void window_rate(double period, uint64_t ticket) {
    static ANativeWindow *window;
    static double rate, wanted;
    static uint64_t since;
    if (!g_win) return;
    if (period != wanted) { wanted = period; since = ticket; }
    if (g_win != window || (period != rate && (period < rate || ticket - since >= 60))) {
        window = g_win;
        rate = period;
        dm_perf_window(window, 1.0 / period);
    }
}

static void log_framegen_rate(uint64_t now, enum framegen_outcome outcome, uint64_t refresh_ns, uint64_t pair_ns) {
    static int was_measured = -1;
    static unsigned count[FG_OUTCOMES];
    static uint64_t submitted0, late0, pair_total, pair_max;
    int measured = framegen_display_clock();
    if (measured != was_measured) { g_fg_sample_ns = 0; was_measured = measured; }
    uint64_t real_now = measured ? g_real_displayed : g_real_presented;
    uint64_t generated_now = measured ? g_generated_displayed : g_generated_presented;
    if (g_fg_sample_ns) {
        ++count[outcome];
        if (outcome == FG_PAIR) {
            pair_total += pair_ns;
            if (pair_ns > pair_max) pair_max = pair_ns;
        }
        if (now - g_fg_sample_ns < 5000000000ull) return;
        uint64_t real = real_now - g_fg_sample_real, generated = generated_now - g_fg_sample_generated;
        double seconds = (now - g_fg_sample_ns) / 1e9;
        VKLOG("frame generation: %.1f real and %.1f total fps %s (%llu generated in %.1fs, Lossless Scaling)",
              real / seconds, (real + generated) / seconds, measured ? "on display" : "submitted (no display feedback)",
              (unsigned long long)generated, seconds);
        VKLOG("[fg] refresh %.2f Hz, input %.2f ms, pairs %u, generated submitted %llu, late presents %llu, pair wall avg/max %.2f/%.2f ms; "
              "skipped refresh_limit=%u target_limit=%u queued=%u bunched=%u stall=%u warmup=%u history=%u no_refresh=%u mode_change=%u movie=%u held=%u pace_off=%u setup=%u present=%u",
              refresh_ns ? 1e9 / refresh_ns : 0, g_fg_cadence.interval_ns / 1e6, count[FG_PAIR],
              (unsigned long long)(g_generated_presented - submitted0), (unsigned long long)(g_pace_slip - late0),
              count[FG_PAIR] ? pair_total / (1e6 * count[FG_PAIR]) : 0, pair_max / 1e6,
              count[FG_REFRESH_LIMIT], count[FG_TARGET_LIMIT], count[FG_QUEUED], count[FG_BUNCHED], count[FG_STALL], count[FG_WARMUP], count[FG_NO_HISTORY],
              count[FG_NO_REFRESH], count[FG_MODE_CHANGE], count[FG_MOVIE], count[FG_HELD], count[FG_PACE_OFF], count[FG_SETUP_FAILED], count[FG_PRESENT_FAILED]);
        if (measured && g_real_latency.samples)
            VKLOG("[fg] real display latency: ready-to-display avg/max %.2f/%.2f ms (%u samples)",
                  g_real_latency.total_ns / (1e6 * g_real_latency.samples), g_real_latency.max_ns / 1e6, g_real_latency.samples);
    }
    g_fg_sample_ns = now;
    g_fg_sample_real = real_now;
    g_fg_sample_generated = generated_now;
    submitted0 = g_generated_presented;
    late0 = g_pace_slip;
    pair_total = pair_max = 0;
    memset(count, 0, sizeof count);
    memset(&g_real_latency, 0, sizeof g_real_latency);
}

static void present_game_frame(vkimg_t *im, const int crop[4], double period, uint64_t ticket, uint64_t ready_ns, int queued) {
    static int was_docked;
    extern uint8_t *dm_fps_state;
    int dm_opmode(void);
    int docked = dm_opmode();
    int movie = dm_fps_state && __atomic_load_n((uint32_t *)(dm_fps_state + 4), __ATOMIC_RELAXED);
    if (vk_lsfg_poll(mono_ns())) g_fg_sample_ns = 0;
    const char *pace = getenv("DM_VK_PACE"); g_pace_on = !(pace && !atoi(pace));
    int enabled = dm_framegen_enabled(), goal = enabled ? dm_framegen_target() : 0;
    int held = dm_game_held() || dm_menu_state() >= 0;
    int wants_fg = ready_ns && g_pace_on && enabled && !movie && !held;
    uint64_t refresh_ns = framegen_display_clock() ? g_refresh_ns :
                          (wants_fg && !dm_external_active() ? dm_display_refresh_ns() : 0);
    int output_fps = wants_fg ? framegen_output_rate(goal, refresh_ns) : 0;
    static int last_goal, last_output, setup_errors;
    static uint64_t retry_at;
    if (goal != last_goal || output_fps != last_output) {
        VKLOG("[fg] display target %d fps, usable %d fps", goal, output_fps);
        g_fg_cadence = (framegen_cadence){0};
        last_goal = goal;
        last_output = output_fps;
        retry_at = 0;
        setup_errors = 0;
    }
    int eligible = wants_fg && refresh_ns && ticket >= retry_at;
    // A title with a patched frame step manages its own game clock in whole
    // guest vsyncs. Pace the display and interpolate its frames as they arrive.
    dm_perf_framegen_rate(eligible && goal && !dm_fps_state ? output_fps : 0);
    if (ready_ns) {
        double vote = period > 0 ? period : 1.0 / 60;
        if (vote > 1 / 30.8 && vote < 1 / 29.5) vote = 1.0 / 30; else if (vote > 1 / 61.5 && vote < 1 / 59.0) vote = 1.0 / 60;   // (c3passo1) held at whole refreshes (30.4, 60.7 a second): the display is asked for the plain rate, as before
        static int game_rate = -1; static uint64_t game_rate_at;
        if (game_rate < 0 || ticket - game_rate_at >= 60) { game_rate = dm_pacing_window_game_rate(); game_rate_at = ticket; }
        if (game_rate) { int nvn_game_fps(void); int gf = nvn_game_fps(); if (gf > 0 && 1.0 / gf < vote) vote = 1.0 / gf; }
        // A 60 fps game needs a 120 Hz mode for midpoints; voting only 60 Hz left interpolation permanently ineligible.
        window_rate(wants_fg && goal ? 1.0 / goal : eligible ? fmin(vote * 0.5, 1.0 / 60) : vote, ticket);
    }
    uint64_t sample = eligible && docked == was_docked ? ready_ns : 0;
    double step = framegen_frame_step(&g_fg_cadence, sample, refresh_ns, queued);
    enum framegen_outcome outcome = g_fg_cadence.outcome;
    if (!g_pace_on) outcome = FG_PACE_OFF;
    else if (movie) outcome = FG_MOVIE;
    else if (held) outcome = FG_HELD;
    else if (!refresh_ns) outcome = FG_NO_REFRESH;
    else if (docked != was_docked) outcome = FG_MODE_CHANGE;
    else if (queued) outcome = FG_QUEUED;
    was_docked = docked;
    int mode = step ? PRESENT_CAPTURE : PRESENT_REAL;
    if (step) {
        int budget = framegen_pair_budget(&g_fg_cadence, output_fps);
        if (budget <= 0) {
            mode = budget == 0 ? PRESENT_HISTORY : PRESENT_REAL;
            // In a refresh-limited mix a history-only real frame occupies one slot.
            if (budget == 0 && g_fg_cadence.interval_ns < 2.0 * refresh_ns) period = refresh_ns / 1e9;
            outcome = FG_TARGET_LIMIT;
            step = 0;
        }
    }
    if (mode == PRESENT_REAL) { vk_lsfg_forget(); g_fg_cpu_present_ns = 0; }

    uint64_t start = step ? mono_ns() : 0;
    // When draining a frame-generation backlog, submit the real frame at the
    // first available FIFO refresh instead of reserving a later display slot.
    if (queued && sample) period = 0;
    enum present_result result = present_window(im, crop, step ? step * 2 : period, ticket, mode);
    if (result == PRESENT_GENERATED) {
        setup_errors = 0;
        if (!swap_make() || present_window(im, crop, step, ticket, PRESENT_AFTER_MIDPOINT) == PRESENT_FAILED)
            outcome = FG_PRESENT_FAILED;
    } else if (result == PRESENT_SETUP_FAILED) {
        outcome = FG_SETUP_FAILED;
        if (!dm_framegen_enabled()) dm_perf_framegen_rate(0);
        if (++setup_errors >= 8 && output_fps) {
            retry_at = ticket + 120;
            setup_errors = 0;
            dm_perf_framegen_rate(0);
        }
    } else if (step) {
        setup_errors = 0;
        outcome = result == PRESENT_NO_HISTORY ? FG_NO_HISTORY : FG_PRESENT_FAILED;
    } else if (mode == PRESENT_HISTORY) {
        setup_errors = 0;
    }
    if (enabled) {
        uint64_t now = mono_ns();
        log_framegen_rate(now, outcome, refresh_ns, start ? now - start : 0);
    }
    else g_fg_sample_ns = 0;
}

// The present thread: mtl_present only queues the frame and returns (as on Apple), so the game thread never waits in vkAcquireNextImageKHR or on the
// swapchain's fences (a FIFO swapchain blocks there until a vsync); the window texture is not drawn again before its blit, because NVN's acquire waits for
// its ticket (mtl_present_wait), and the blit's submission comes after the frame's own on the one queue. DM_VK_SYNC_PRESENT=1 presents on the game thread.
#define PQ_N 4
static struct { vkimg_t *im; int crop[4], has_crop; uint64_t n, ready_ns; double period; } g_pq[PQ_N];
static uint64_t g_pq_head, g_pq_tail, g_pq_done;   // queued [tail, head), presents up to ticket g_pq_done are blitted
static pthread_mutex_t g_pq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_pq_cv = PTHREAD_COND_INITIALIZER;
// While the game is held (the pause menu) no frame comes: dm_overlay_redraw presents the last one again with what the overlay now shows.
static _Atomic int g_redraw;
void dm_overlay_redraw(void) { atomic_store(&g_redraw, 1); pthread_mutex_lock(&g_pq_mu); pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu); }
static void *present_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk present");
    typeof(g_pq[0]) last = {0};
    for (;;) {
        pthread_mutex_lock(&g_pq_mu);
        while (g_pq_tail == g_pq_head && !atomic_load(&g_redraw)) {
            // With the pause menu open the game sends no frame, so nothing would be presented between two touches and a dragged slider would only move on the next
            // touch event. Present the last frame again at 30 Hz instead (a 33 ms timer, not the panel's vsync), which is what makes the menu follow the finger
            if (dm_menu_state() >= 0 || (dmui_wants_frame && dmui_wants_frame())) {
                struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);   // (the condvar's clock: pthread_cond_timedwait takes an absolute time on it)
                ts.tv_nsec += 33333333; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                if (pthread_cond_timedwait(&g_pq_cv, &g_pq_mu, &ts)) break;   // (timed out: a redraw; a state change that came in lands here too)
            } else pthread_cond_wait(&g_pq_cv, &g_pq_mu);
        }
        atomic_store(&g_redraw, 0);
        if (g_pq_tail == g_pq_head) {   // a redraw, no new frame
            pthread_mutex_unlock(&g_pq_mu);
            if (last.im) {
                pthread_mutex_lock(&g_present_mu);
                vk_lsfg_poll(mono_ns());
                if (dm_game_held() || !dm_framegen_enabled()) {
                    g_fg_cadence = (framegen_cadence){0};
                    g_fg_sample_ns = 0;
                    vk_lsfg_forget();
                    dm_perf_framegen_rate(0);
                }
                if (swap_make()) present_window(last.im, last.has_crop ? last.crop : NULL, -1, 0, PRESENT_REAL);
                pthread_mutex_unlock(&g_present_mu);
            }
            continue;
        }
        typeof(g_pq[0]) e = g_pq[g_pq_tail % PQ_N];
        int queued = g_pq_head - g_pq_tail > 1;
        pthread_mutex_unlock(&g_pq_mu);
        pthread_mutex_lock(&g_present_mu);
        if (e.im && swap_make()) {
            last = e;
            present_game_frame(e.im, e.has_crop ? e.crop : NULL, e.period, e.n, e.ready_ns, queued);
        } else { vk_lsfg_forget(); dm_perf_framegen_rate(0); }
        pthread_mutex_unlock(&g_present_mu);
        pthread_mutex_lock(&g_pq_mu); g_pq_tail++; g_pq_done = e.n; pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu);
    }
    return NULL;
}
static void present_thread_start(void) { pthread_t t; pthread_create(&t, NULL, present_thread, NULL); pthread_detach(t); }
static uint64_t present_enqueue(vkimg_t *im, const int crop[4], uint64_t n, double period, uint64_t ready_ns) {   // im NULL: still complete its ticket in order
    static int sync = -1; static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (sync < 0) sync = getenv("DM_VK_SYNC_PRESENT") != NULL;
    if (sync || !dm_front_window()) {   // headless: nothing to show; or presenting on this thread
        if (sync && im) {
            pthread_mutex_lock(&g_present_mu);
            if (swap_make()) {
                if (ready_ns) window_rate(period > 0 ? period : 1.0 / 60, n);
                present_window(im, crop, period, n, PRESENT_REAL);
            }
            pthread_mutex_unlock(&g_present_mu);
        }
        pthread_mutex_lock(&g_pq_mu); if (g_pq_tail == g_pq_head) g_pq_done = n; pthread_mutex_unlock(&g_pq_mu);   // done at once (after any queued ones)
        return n;
    }
    pthread_once(&once, present_thread_start);
    pthread_mutex_lock(&g_pq_mu);
    while (g_pq_head - g_pq_tail >= PQ_N) pthread_cond_wait(&g_pq_cv, &g_pq_mu);   // never more than PQ_N frames behind
    typeof(g_pq[0]) *e = &g_pq[g_pq_head % PQ_N]; e->im = im; e->n = n; e->period = period; e->ready_ns = ready_ns; e->has_crop = crop != NULL; if (crop) memcpy(e->crop, crop, sizeof e->crop);
    g_pq_head++; pthread_cond_broadcast(&g_pq_cv);
    pthread_mutex_unlock(&g_pq_mu);
    return n;
}
void dm_perf_frame(double period); void dm_perf_frame_cost(int64_t replay_ns, int64_t gpu_ns);   // perf_android.c
extern struct { uint64_t draws, skip_prog, skip_rt, skip_pipe, passes, folded, dispatches, pipes_built, rt_kept, ns_exec, ns_desc, ns_pipe, max_pass_draws; } g_vkst;   // (the replay's counters, gfx_vk_exec.c: declared once here, nx2arm-c3 [c3flash] reads them too)
// (c3loghi1) the makers' logos: 16:9 films the game puts at the left of its picture, which is 20:9 here (1920 of 2400 pixels, the user's screenshot). As long as they last that part alone is shown, in the
// middle (present_window). They last from the start to the first picture made of more than a film's few draws, or the first line of a menu; never again after that. Only with the wide picture
#define C3_LOGO_DRAWS 12
static int c3_logo_now(uint64_t draws, uint64_t n) {
    static int over; int dm_c3_intro(void) __attribute__((weak)), dm_c3_menu_seen(void) __attribute__((weak)); static uint64_t was = ~0ull; static int lines;
    if (over) return 0; if (!dm_is_c3 || !dm_is_c3() || !dm_c3_intro || !dm_c3_intro() || (dm_c3_aspect && dm_c3_aspect())) { over = 1; return 0; }
    if (draws != was && lines < 60) { lines++; VKLOG("[c3intro] picture %llu: %llu draws", (unsigned long long)n, (unsigned long long)draws); } was = draws;
    if (draws > C3_LOGO_DRAWS || (dm_c3_menu_seen && dm_c3_menu_seen())) { over = 1; VKLOG("[c3intro] the logos are over at picture %llu (%llu draws)", (unsigned long long)n, (unsigned long long)draws); return 0; }
    return 1;
}
uint64_t mtl_present(const tex_t *t, double period, const int crop[4]) {
    vk_init();
    { uint64_t vk_replay_ns(void); double vk_gpu_ms_recent(void);   // what else the frame costs: its replay and its GPU time
      static uint64_t last_exec; uint64_t ex = vk_replay_ns(), rp = ex - last_exec; last_exec = ex; double g = vk_gpu_ms_recent(); int64_t gn = g > 0 ? (int64_t)(g * 1e6) : 0;
      dm_perf_frame_cost((int64_t)rp, gn); }
    dm_perf_frame(period);   // paced to the game's frame period, and its work time reported to ADPF
    uint64_t n = ++g_presents;
    uint64_t ready_ns = mono_ns();
    // without display times (no VK_GOOGLE_display_timing, no window, or none came back) the hand-over time stands in, as before: the governor's late check needs readings
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded);
      present_time_begin(n, disp ? 0 : ready_ns, ready_ns); }
    vkimg_t *im = vk_tex(t);
    static uint64_t no_img, undrawn, shown;
    if (n == 600) { void crash_handlers_check(const char *when); crash_handlers_check("after 600 presents"); }
    if (n % 600 == 0) {
        extern uint64_t g_ubd_landed, g_ubd_superseded, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_gpu_ns, g_pkg_n, g_pkg_bytes, g_pkg_ns, g_set_hits, g_set_new, g_set_key_bypass, g_ubd_racy, g_ns_set_build, g_ns_set_hash, g_ns_set_new, g_set_memo, g_set_memo_bad;
        static uint64_t psb, psh, psn, pe, pd, pp, ps, pb, pdr, pg, pkn, pkb, pkt, psm;
        VKLOG("replay up to present %llu: draws %llu, skipped (no program %llu, no target %llu, no pipeline %llu), passes %llu, clears folded %llu, dispatches %llu, pipelines %llu; presents shown %llu, no image %llu, never drawn %llu; uniform updates landed %llu (superseded %llu, shadows %llu, CPU reads racing a GPU write %llu), same targets kept %llu, most draws in one pass %llu",
              (unsigned long long)n, (unsigned long long)g_vkst.draws, (unsigned long long)g_vkst.skip_prog, (unsigned long long)g_vkst.skip_rt, (unsigned long long)g_vkst.skip_pipe,
              (unsigned long long)g_vkst.passes, (unsigned long long)g_vkst.folded, (unsigned long long)g_vkst.dispatches, (unsigned long long)g_vkst.pipes_built,
              (unsigned long long)shown, (unsigned long long)no_img, (unsigned long long)undrawn, (unsigned long long)g_ubd_landed, (unsigned long long)g_ubd_superseded, (unsigned long long)g_ubd_shadows, (unsigned long long)g_ubd_racy, (unsigned long long)g_vkst.rt_kept, (unsigned long long)g_vkst.max_pass_draws);
        double nd = g_vkst.draws > pdr ? (double)(g_vkst.draws - pdr) / 600 : 0;
        VKLOG("replay per frame (last 600): %.0f draws, replay %.2f ms (descriptor sets %.2f, pipeline keys %.2f), queue submit %.2f ms, uniform shadows %.0f KB; GPU busy %.2f ms; texture uploads %.1f (%.2f MB, %.2f ms); descriptor sets reused %llu, new %llu, key arena bypasses %llu (collecting %.2f ms, hashing %.2f, new ones %.2f), kept per stage %.0f a frame (memo differences %llu)",
              nd, (g_vkst.ns_exec - pe) / 6e8, (g_vkst.ns_desc - pd) / 6e8, (g_vkst.ns_pipe - pp) / 6e8, (g_ns_submit - ps) / 6e8, (g_ubd_bytes - pb) / 600.0 / 1024, (g_gpu_ns - pg) / 6e8, (g_pkg_n - pkn) / 600.0, (g_pkg_bytes - pkb) / 600.0 / 1048576, (g_pkg_ns - pkt) / 6e8, (unsigned long long)g_set_hits, (unsigned long long)g_set_new, (unsigned long long)g_set_key_bypass, (g_ns_set_build - psb) / 6e8, (g_ns_set_hash - psh) / 6e8, (g_ns_set_new - psn) / 6e8,
              (g_set_memo - psm) / 600.0, (unsigned long long)g_set_memo_bad);
        { extern uint64_t g_order_kept, g_order_ended; static uint64_t pk, pn;   // gfx_vk_exec.c g_order_keep
          if (g_order_kept + g_order_ended > pk + pn) VKLOG("order-only barriers per frame (last 600): %.1f kept inside their pass, %.1f ended it", (g_order_kept - pk) / 600.0, (g_order_ended - pn) / 600.0);
          pk = g_order_kept; pn = g_order_ended; }
        void vk_pass_report(void); vk_pass_report();
        { static int lf = -1; if (lf < 0) { const char *e = getenv("DM_LOG_FPS"); lf = e && atoi(e) > 0; }   // the descriptor caches (gfx_vk_exec.c), only with DM_LOG_FPS=1
          if (lf) { extern uint64_t g_memo_why[6], g_cbpath[3], g_cbmiss[3], g_rmemo_hit, g_rmemo_put, g_tvc_hit, g_tvc_miss, g_tvc_cold, g_c2_hit, g_c2_put, g_drv_content;
            static uint64_t pw[6], pc[3], pm[3], prh, prp, pth, ptm, ptc, p2h, p2p, pdc;
            VKLOG("descriptor caches per frame (last 600): stage memo kept %.0f, missed for the shader %.0f, a binding %.0f, the tables %.0f, a constant buffer %.0f, "
                  "other %.0f; stage sets found again by their bindings %.0f, stored %.0f; driver segments found by their slots %.0f, built for them %.0f, built by content %.0f; constant buffer descriptors from the pool %.0f, copied across chunks %.0f, "
                  "from deferred updates %.0f; constant buffer misses: another buffer %.0f, another range %.0f, a static buffer's offset %.0f; texture views %.0f found, "
                  "%.0f made (%.0f an earlier submission's)",
                  (g_memo_why[0] - pw[0]) / 600.0, (g_memo_why[1] - pw[1]) / 600.0, (g_memo_why[2] - pw[2]) / 600.0, (g_memo_why[3] - pw[3]) / 600.0,
                  (g_memo_why[4] - pw[4]) / 600.0, (g_memo_why[5] - pw[5]) / 600.0, (g_rmemo_hit - prh) / 600.0, (g_rmemo_put - prp) / 600.0,
                  (g_c2_hit - p2h) / 600.0, (g_c2_put - p2p) / 600.0, (g_drv_content - pdc) / 600.0,
                  (g_cbpath[0] - pc[0]) / 600.0, (g_cbpath[1] - pc[1]) / 600.0, (g_cbpath[2] - pc[2]) / 600.0, (g_cbmiss[0] - pm[0]) / 600.0,
                  (g_cbmiss[1] - pm[1]) / 600.0, (g_cbmiss[2] - pm[2]) / 600.0, (g_tvc_hit - pth) / 600.0, (g_tvc_miss - ptm) / 600.0, (g_tvc_cold - ptc) / 600.0);
            p2h = g_c2_hit; p2p = g_c2_put; pdc = g_drv_content; memcpy(pw, g_memo_why, sizeof pw); memcpy(pc, g_cbpath, sizeof pc); memcpy(pm, g_cbmiss, sizeof pm);
            prh = g_rmemo_hit; prp = g_rmemo_put; pth = g_tvc_hit; ptm = g_tvc_miss; ptc = g_tvc_cold; } }
        void vk_dq_report(void); vk_dq_report();   // gfx_vk_dq.c, with DM_VK_MT_REPLAY
        pe = g_vkst.ns_exec; pd = g_vkst.ns_desc; pp = g_vkst.ns_pipe; ps = g_ns_submit; pb = g_ubd_bytes; pdr = g_vkst.draws; pg = g_gpu_ns; pkn = g_pkg_n; pkb = g_pkg_bytes; pkt = g_pkg_ns; psb = g_ns_set_build; psh = g_ns_set_hash; psn = g_ns_set_new; psm = g_set_memo;
    }
    {   // nx2arm-c3 (black flashes): one line per odd frame, [c3flash]: few draws for the scene it was showing, draws skipped (no pipeline yet / no program / no target),
        // pipelines built in the frame, the game's present gap (a video catching up shows as short gaps after a long one), the image it presents (size, a new one), or none
        static uint64_t ld, lsp, lsr, lsg, lps, lpb; static double avg; static uint64_t lt; static const void *limg; static int lines, on = -1;
        if (on < 0) { const char *e = getenv("DM_C3_FLASHLOG"); on = e && atoi(e) > 0; }   // (off unless DM_C3_FLASHLOG=1)
        uint64_t d = g_vkst.draws - ld, sp = g_vkst.skip_pipe - lsp, sr = g_vkst.skip_rt - lsr, sg = g_vkst.skip_prog - lsg, ps = g_vkst.passes - lps, pb = g_vkst.pipes_built - lpb;
        ld = g_vkst.draws; lsp = g_vkst.skip_pipe; lsr = g_vkst.skip_rt; lsg = g_vkst.skip_prog; lps = g_vkst.passes; lpb = g_vkst.pipes_built;
        uint64_t now = ready_ns; double gap = lt ? (now - lt) / 1e6 : 0; lt = now;
        int few = avg > 30 && (double)d < avg * 0.4, odd = few || sp || sr || sg || !im || (im && im->layout != VK_IMAGE_LAYOUT_GENERAL) || (period > 0 && gap > period * 1000 * 1.8) || (n > 300 && gap > 0 && gap < 8);
        if (on && n > 60 && odd && lines < 1500) { lines++;
            VKLOG("[c3flash] present %llu: draws %llu (usual %.0f)%s, passes %llu, skipped: no pipeline %llu, no target %llu, no program %llu; pipelines built %llu; gap %.1f ms; image %s%s",
                  (unsigned long long)n, (unsigned long long)d, avg, few ? " FEW" : "", (unsigned long long)ps, (unsigned long long)sp, (unsigned long long)sr, (unsigned long long)sg, (unsigned long long)pb, gap,
                  !im ? "NONE" : im->layout != VK_IMAGE_LAYOUT_GENERAL ? "NEVER DRAWN" : "ok", im && (const void *)im != limg ? " (another image)" : ""); }
        {   // the draws of each frame in a row of 30 ([c3draws]): a layer the game leaves out now and then (the menu's rain on the glass every 4 s) shows as a dip
            static char row[30 * 6 + 8]; static int rn, rlines; int k = (int)strlen(row);
            if (k < (int)sizeof row - 7) snprintf(row + k, sizeof row - (size_t)k, "%llu ", (unsigned long long)d);
            if (++rn == 30) { if (on && rlines++ < 400) VKLOG("[c3draws] presents %llu-%llu: %s", (unsigned long long)(n - 29), (unsigned long long)n, row); row[0] = 0; rn = 0; }
        }
        if (d) avg = avg > 0 ? avg * 0.9 + (double)d * 0.1 : (double)d;
        limg = im;
    }
    if (!im) { no_img++; return present_enqueue(NULL, NULL, n, period, ready_ns); }
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) { undrawn++; return present_enqueue(NULL, NULL, n, period, ready_ns); }   // never drawn into: nothing to show yet
    shown++; atomic_fetch_add(&g_fps_frames, 1); fg_note();
    if (shot_wanted(n)) shot(im, n);
    c3_black_check(im, n); if (c3_fade_present) c3_fade_present(n, g_c3_light);   // nx2arm-c3
    { void vk_pass_dump_poll(uint64_t done); uint64_t vk_fence_done(void); vk_pass_dump_poll(vk_fence_done()); void vk_pass_frame(void); vk_pass_frame(); void vk_tex_sweep(void); vk_tex_sweep(); }
    if (n % 1800 == 0) {   // every ~30 s: the pipeline cache to disk on a thread of its own (an Android app can be killed without any exit path)
        void vk_pipeline_cache_save(void); pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &a, (void *(*)(void *))(void *)vk_pipeline_cache_save, NULL); pthread_attr_destroy(&a);
    }
    // A game that crops its layer through vi (hle_vi.c) and not through its NVN window: The Legend of Zelda: Link's Awakening in handheld mode keeps a 1920x1080
    // window texture, draws into its 1280x720 corner and calls vi::SetLayerCrop 0,0 1280x720. Without the window's own crop the whole texture was shown and the picture
    // sat at its own size in one corner of the screen. The vi crop stands in only when the window has none and it lies inside the image
    int vcrop[4];
    if (im && !(crop && crop[2] > 0 && crop[3] > 0)) {
        void dm_vi_layer_crop(int c[4]); dm_vi_layer_crop(vcrop);
        if (vcrop[2] > 0 && vcrop[3] > 0 && vcrop[0] + vcrop[2] <= (int)im->w && vcrop[1] + vcrop[3] <= (int)im->h) crop = vcrop;
    }
    int lcrop[4]; { static uint64_t ld; uint64_t d = g_vkst.draws - ld; ld = g_vkst.draws; static int since; if (g_c3_logo_w && ++since > 12) g_c3_logo_w = 0;   // (c3loghi1; the last ones may still be in the line)
        if (c3_logo_now(d, n) && im) { int full = crop && crop[2] > 0 ? crop[2] : (int)im->w; lcrop[0] = crop ? crop[0] : 0; lcrop[1] = crop ? crop[1] : 0; lcrop[2] = full * 4 / 5; lcrop[3] = crop && crop[3] > 0 ? crop[3] : (int)im->h; crop = lcrop; g_c3_logo_w = full; since = 0; } }
    if (c3_fade_hide && c3_fade_hide()) { im = NULL; crop = NULL; }   // nx2arm-c3 (DM_C3_DRVTEST): a dark present of a mode under test is not shown, the last picture stays up
    return present_enqueue(im, crop, n, period, ready_ns);
}
// OpenGL ES games (gl_android.c): their frames are AHardwareBuffers the device's GL driver drew, imported as images and shown as an NVN window texture is
vkimg_t *vk_image_from_ahb(AHardwareBuffer *ahb, uint32_t w, uint32_t h) {
    vk_init();
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap)) { VKRED_ONCE(92, "vkGetAndroidHardwareBufferPropertiesANDROID failed for a GL frame buffer"); return NULL; }
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    vkimg_t *im = calloc(1, sizeof *im);
    if (vkCreateImage(V.dev, &ci, NULL, &im->img)) { VKRED_ONCE(93, "vkCreateImage for a GL frame buffer failed"); free(im); return NULL; }
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, NULL, ahb};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp, im->img, VK_NULL_HANDLE};
    uint32_t mt = 0; while (mt < 32 && !(ap.memoryTypeBits & (1u << mt))) mt++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded, ap.allocationSize, mt};
    if (vkAllocateMemory(V.dev, &ai, NULL, &im->mem) || vkBindImageMemory(V.dev, im->img, im->mem, 0)) { VKRED_ONCE(94, "importing a GL frame buffer into Vulkan failed");
        if (im->mem) vkFreeMemory(V.dev, im->mem, NULL); vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL; }   // (tried again at the next frame: nothing of this one stays)
    im->fmt = VK_FORMAT_R8G8B8A8_UNORM; im->w = w; im->h = h; im->d = im->layers = im->levels = im->samples = 1; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKLOG("GL frame buffer %ux%u imported (memory type %u, %llu bytes)", w, h, mt, (unsigned long long)ap.allocationSize);
    return im;
}
uint64_t vk_present_vkimg(vkimg_t *im, double period) {
    vk_init();
    dm_perf_frame(period);
    uint64_t n = ++g_presents;
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded); struct timespec ts; if (!disp) clock_gettime(CLOCK_MONOTONIC, &ts);
      present_time_begin(n, disp ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, 0); }
    atomic_fetch_add(&g_fps_frames, 1); fg_note();
    if (shot_wanted(n) && im->layout == VK_IMAGE_LAYOUT_GENERAL) shot(im, n);
    return present_enqueue(im, NULL, n, period, 0);
}
void mtl_present_wait(uint64_t tk) {   // NVN acquire: the window texture's last present has been blitted (the game may draw into it again)
    if (!tk) return;
    pthread_mutex_lock(&g_pq_mu);
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 1;
    while (g_pq_done < tk && pthread_cond_timedwait(&g_pq_cv, &g_pq_mu, &dl) == 0) {}
    pthread_mutex_unlock(&g_pq_mu);
}
double mtl_presented_time(uint64_t n) { return present_time_get(n); }
double vk_refresh_ms(void) { return V.has_dtiming && g_pres_recorded && g_refresh_ns ? g_refresh_ns / 1e6 : 0; }   // perf_android.c's late check: the display's refresh, when display times are what it gets
uint32_t mtl_present_qos(void) { return 0; }
int mtl_link_active(void) { return 0; }
int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns) { (void)vsyncs; (void)timeout_ns; return 0; }
int mtl_has_window(void) { return dm_front_window() != NULL; }
int mtl_display_hz(void) { return 60; }
int mtl_fps_target(void) { return DM_GAME_FPS_TARGET > 0 ? DM_GAME_FPS_TARGET : 60; }
// The adaptive frame rate's ceiling (perf_android.c fps_cap_step): the profile's fps_ceiling (30, or 0 for none; Cardfight!! Vanguard Dear Days 2 and Pokémon Mystery Dungeon Rescue Team DX set it), which
// DM_FPS_CEILING overrides (porter's --fps60 writes 0). A game whose host frame step is on (the rewriter's state page, loader.c dm_fps_state) gets none whatever the key says:
// its holds are the frame step's (Breath of the Wild's VFR override fixes its step at one vsync, which a 30 fps ceiling would run at half speed)
extern uint8_t *dm_fps_state;
int dm_fps_ceiling(void) {
    static int c = -1;
    if (c < 0) { c = dm_pacing_ceiling(); if (c != 30 || dm_fps_state) c = 0; }   // dm_pacing.c
    return c;
}
void mtl_xv_window_tex(uint64_t serial) { (void)serial; }
void mtl_prog_release(prog_t *p) { (void)p; }
