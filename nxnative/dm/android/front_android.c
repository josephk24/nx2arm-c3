// Android port: the host front end (dm/host/front.h), in two forms.
//   dmhost executable (adb shell): headless, the guest runs on the calling thread as on the Mac without DM_WINDOW; no window, no input, no text entry.
//   libdmhost.so in the app (a NativeActivity, no Java): ANativeActivity_onCreate lays out the game's files in the app's external files folder
//   (/sdcard/Android/data/<package>/files: mods/ = the rewritten modules, RomFS/ (or env.txt's DM_ROMFS: romfs_readable), shaders.dmsv; env.txt = KEY=VALUE switches; log.txt = the log), keeps saves in
//   internal storage, and starts the host on a thread of its own. The window goes to the Vulkan backend's swapchain (dm_front_window); game controllers
//   (KEYCODE_BUTTON_*, sticks, triggers, hat) are each a player of their own, the first one used player 1 (pad_slots.h); touches go to the game's touch screen and
//   the touch gamepad is player 1's; shaking the device shakes player 1's controller and turning it turns the controller's six-axis sensor (the gyroscope);
//   leaving and coming back pauses as on iOS.
#include "dm.h"
#include "front.h"
#include "lossless_dll.h"
#include "dm_input.h"
#include "front_input.h"   // the plain-data input surface: the core below, the shells feed it
#include "locale_android.h"   // select_game_language: the game's language from the device's locale
#include "pad_slots.h"
#include "c3_hudmap.h"   // Crysis 3: the high minimap's place
#include "overlay_layout.h"
#include "stick_axis.h"
#include "pixel_font.h"
#include "saves_android.h"
#include <math.h>
#include <time.h>
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/input.h>
#include "external_input_event.h"
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/window.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/sensor.h>
#include <errno.h>
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#if __has_include("dm_build_info.h")
#include "dm_build_info.h"   // build.py: the nx2android version and commit (log_build_line)
#else
#define DM_BUILD_VERSION "unknown"
#define DM_BUILD_DESCRIBE "unknown"
#define DM_BUILD_FROM "none"
#endif
#include <unistd.h>

void front_run(void (*guest)(void)) { guest(); }
void *front_metal_layer(void) { return NULL; }
int front_screen_max_fps(void) { return 0; }
void front_screen_match(int fps) { (void)fps; }
// front_text_input (the game's software keyboard, hle_swkbd.c) is further down, with the text entry

// ---------------- the app ----------------
// 宿主上下文：两种形态都填——NativeActivity 形态由 onCreate 从 act 取，App 的 JNI 形态由适配层取。
// （Java 方法回调、APK 资产、温度/手柄热插拔的监视线程都要用。）
static struct {
    JavaVM *vm;
    JNIEnv *env;             // 主线程的 env（只在主线程调用点用；别的线程自己 Attach）
    jobject activity;        // 宿主活动的 Java 对象（Java 方法回调的 this）
    AAssetManager *assets;   // APK 的资产（主题与字体；App 形态是 App 自己的）
    char internal[512];      // 内部目录（存档与临时文件）
} g_host;
static jmethodID g_audio_menu_method;
static jmethodID g_exit_method;   // the App shell's exitGame (GameActivity.endProcess: finish + the process goes); absent in the standalone shell
static ANativeActivity *g_na_act;   // the standalone shell's NativeActivity (ANativeActivity_onCreate): menu_exit's finish() fallback
static jmethodID g_lossless_import_method;
void dm_overlay_redraw(void);
__attribute__((weak)) int vk_lsfg_validate_dll(const void *data, size_t size);
int dm_menu_audio_available(void) { return g_audio_menu_method != NULL; }
int dm_menu_lossless_import_available(void) { return g_lossless_import_method != NULL; }
JNIEXPORT jboolean JNICALL Java_org_nx2a_GameFiles_validLossless(JNIEnv *e, jclass cls, jbyteArray bytes) {
    (void)cls;
    if (!bytes || !vk_lsfg_validate_dll) return JNI_FALSE;
    jsize n = (*e)->GetArrayLength(e, bytes);
    if (n <= 0 || (size_t)n > LSFG_DLL_MAX_SIZE) return JNI_FALSE;
    jbyte *data = (*e)->GetByteArrayElements(e, bytes, NULL);
    if (!data) return JNI_FALSE;
    int ok = vk_lsfg_validate_dll(data, (size_t)n);
    (*e)->ReleaseByteArrayElements(e, bytes, data, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT void JNICALL Java_org_nx2a_GameFiles_losslessImported(JNIEnv *e, jclass cls) {
    (void)e; (void)cls; dm_overlay_redraw();
}
AAssetManager *dm_front_assets(void) { return g_host.assets; }   // the APK's assets (overlay_theme.c: the gamepad's theme)
static pthread_mutex_t g_win_mu = PTHREAD_MUTEX_INITIALIZER;
static ANativeWindow *g_win, *g_external_win;
static _Atomic int g_external_active;
static _Atomic unsigned g_external_epoch;
static _Atomic uint64_t g_ext_buttons, g_ext_presses;
static _Atomic int g_ext_lx, g_ext_ly, g_ext_rx, g_ext_ry, g_ext_menu;
ANativeWindow *dm_front_window(void) { pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_external_win ? g_external_win : g_win; pthread_mutex_unlock(&g_win_mu); return w; }
static ANativeWindow *phone_window(void) { pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_win; pthread_mutex_unlock(&g_win_mu); return w; }
int dm_external_active(void) { return atomic_load(&g_external_active); }
__attribute__((weak)) void vk_window_lost(void) {}   // the backend lets go of the window's swapchain before the window goes
static void on_window_created(ANativeActivity *a, ANativeWindow *w) { (void)a; pthread_mutex_lock(&g_win_mu); g_win = w; pthread_mutex_unlock(&g_win_mu); }
static void on_window_destroyed(ANativeActivity *a, ANativeWindow *w) { (void)a; (void)w; pthread_mutex_lock(&g_win_mu); g_win = NULL; pthread_mutex_unlock(&g_win_mu); vk_window_lost(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalSurface(JNIEnv *env, jclass cls, jobject surface) {
    (void)cls;
    ANativeWindow *w = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (!w && (*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);   // fromSurface failed: leave no pending exception behind
    dm_front_external_window(w);
}

// The external display's window (front_input.h): both shells arrive here (the upstream ExternalActivity JNI
// and the app's adapter). Ownership moves with the pointer: the fromSurface reference the caller holds is
// the core's, and the core releases old when the window is replaced or lost.
void dm_front_external_window(ANativeWindow *next) {
    pthread_mutex_lock(&g_win_mu); ANativeWindow *old = g_external_win; g_external_win = next; atomic_fetch_add(&g_external_epoch, 1); atomic_store(&g_external_active, next != NULL); pthread_mutex_unlock(&g_win_mu);
    vk_window_lost();
    if (old) ANativeWindow_release(old);
    if (!next) { atomic_store(&g_ext_buttons, 0); atomic_store(&g_ext_presses, 0); atomic_store(&g_ext_menu, 0); dm_input_set(0, 0, 0, 0, 0); }
}

int dm_front_caps(void) { return DM_FRONT_CAPS_EXTERNAL; }

void dm_focus_set(int st); void dm_audio_suspend(int on); void guest_clock_freeze_for(int reason, int on); void dm_gfx_suspend(int on);
// ---- settings (the pause menu's), kept in the files folder as KEY=VALUE lines ----
static char g_root[512];
const char *dm_front_root(void) { return g_root; }   // overlay_theme.c: the pack carries the theme as plain files (the app's play shape; an APK of its own answers from its assets when the folder lacks them)
static _Atomic int g_set_overlay = 1, g_set_rumble = 1, g_set_fps;   // the gamepad shown; the game's rumble (the keys' taps: g_hapt); the frame rate counter (top left)
static _Atomic int g_set_framegen, g_set_fg_target = 60;
static _Atomic int g_set_opacity = 60;   // the gamepad's opacity, percent (OV_OPACITY_MIN..MAX: the menu's Opacity slider)
static _Atomic int g_set_sr;   // Super resolution: the game's picture upscaled into a larger window by the present pass (gfx_vk_present.c sr_ready)
static _Atomic int g_set_stretch;   // Fill screen: the present stretches the picture over the whole window, aspect ignored (gfx_vk_present.c); the menu row persists stretch= in the pack's settings.txt once pressed (it then shadows env.txt's DM_VK_STRETCH, as sr= does)
static _Atomic int g_set_sharp;   // its Sharpness, percent by 25 (the menu's slider, settings.txt sharpness=)
static _Atomic int g_set_fps_tgt;   // the game's frame-rate limit from the menu: 0 the game's own, 60 or 30 (DM_FPS_TARGET, applied over env.txt's once chosen; settings.txt fps_target=)
static _Atomic int g_set_fps_pin;   // the frame-rate pin from the menu: 0 follows the governor, 60, 40 or 30 pins it (DM_FPS_PIN, live; settings.txt fps_pin=)
static _Atomic int g_set_gpu_turbo;   // the GPU's turbo clock from the menu (DM_GPU_TURBO=1; settings.txt gpu_turbo=)
static _Atomic int g_motion_on = 1;   // the pause menu's Motion aiming row (motion_set): the gyroscope feeds player 1's six-axis sensor; shake_start reads DM_MOTION once, settings.txt's motion= shadows it from the first press
static _Atomic int g_set_grid;   // the layout editor's Snap to grid
static _Atomic int g_set_zone;   // the sticks' touch area: 0 their circles, 1 half the screen each (overlay_layout.h dm_overlay_stick_zone)
// the menu button in play (issue #397): env.txt's DM_MENU_BUTTON=0 (porter port --no-menu-button) leaves it out, as a control the player hid (dm_overlay_hidden):
// not drawn and not touchable, on the gamepad and over the pause menu, so its corner of the screen is the game's. Back (the system's back gesture or key) and a
// controller's Home/Menu key open the menu (handle_event); the layout editor shows it darkened. The external screen's gamepad keeps it (externalOverlay)
static _Atomic int g_menu_btn = 1;
// nx2arm-c3 (c3forma1): the picture's shape. The port writes 20:9 in the game's main (porter/mods mods.json pack_replace); the shape is put at those same places in memory as the main is read,
// so the file stays as it is. Only in the exported game, which has no start page: the menu's row (settings.txt c3shape=) counts from the next start. In the app the start page chooses, as before
static int g_c3_exported;   // this is the exported game (a package of its own), not our app
int dm_c3_exported(void); int dm_c3_exported(void) { return g_c3_exported; }
static _Atomic int g_c3shape = -1;   // the row: 0 automatic (by the phone's screen), 1 20:9, 2 16:9, 3 16:10; -1 no line yet: what the start page had chosen (aspect= 1 / 2), else automatic
static int g_c3shape_old, g_c3_scr;   // aspect= as the start page wrote it; the screen's long side / short side * 1000, 0 not known
static _Atomic int g_c3_aspect;   // this run's: 0 20:9 (fills the window), 1 16:9, 2 16:10
int dm_c3_aspect(void) { return atomic_load(&g_c3_aspect); }
int dm_c3_shape_saved(void); int dm_c3_shape_saved(void) { int v = atomic_load(&g_c3shape); return v >= 0 ? v : g_c3shape_old ? g_c3shape_old + 1 : 0; }
static int c3_shape_of(int row, int scr) { return row ? row - 1 : !scr || scr >= 1950 ? 0 : scr >= 1690 ? 1 : 2; }   // automatic: 18:9 and longer 20:9, about 16:9 16:9, tablets 16:10
void dm_c3_shape_main(uint8_t *b, size_t n, const char *dir);
void dm_c3_shape_main(uint8_t *b, size_t n, const char *dir) {   // loader.c map_image: the main just read, still writable
    static const float A[3] = {20.f / 9, 16.f / 9, 1.6f}; static const char *const N[3] = {"20:9", "16:9", "16:10"};
    if (!dm_is_c3() || !g_c3_exported) return;
    int want = c3_shape_of(dm_c3_shape_saved(), g_c3_scr), have = 0; uint32_t f[3]; memcpy(f, A, sizeof f); static uint32_t at[256]; int k = 0;
    { char p[1100], l[4096]; snprintf(p, sizeof p, "%s/aspect.txt", dir); FILE *h = fopen(p, "r"); size_t sz = 0;   // the start page wrote the file itself: its places
      while (h && fgets(l, sizeof l, h)) { if (!strncmp(l, "size=", 5)) sz = strtoull(l + 5, NULL, 10);
          else if (!strncmp(l, "at=", 3) && sz == n) for (char *s = l + 3, *e; k < 256; s = e + 1) { unsigned long long o = strtoull(s, &e, 10); if (e == s) break; if (o + 4 <= n) at[k++] = (uint32_t)o; if (*e != ',') break; } }
      if (h) fclose(h); }
    if (k) { uint32_t v; memcpy(&v, b + at[0], 4); for (have = 0; have < 3 && f[have] != v; have++) ; for (int i = 0; i < k && have < 3; i++) { memcpy(&v, b + at[i], 4); if (v != f[have]) have = 3; } if (have == 3) k = have = 0; }   // (a new port since: its own 20:9)
    if (want != have) {
        if (!k) for (uint8_t *s = b; k < 256 && (s = memmem(s, n - (size_t)(s - b), f, 4)); s += 4) at[k++] = (uint32_t)(s - b);
        if (!k || k == 256) { LOG("[RED] [c3forma] %d places of the shape in the main: it stays %s", k, N[have]); want = have; }
        else for (int i = 0; i < k; i++) memcpy(b + at[i], &f[want], 4);
    }
    atomic_store(&g_c3_aspect, want);
    LOG("[c3forma] the picture's shape: %s (row %d, screen %d.%03d, the file's %s, %d places)", N[want], dm_c3_shape_saved(), g_c3_scr / 1000, g_c3_scr % 1000, N[have], k);
}
static void c3_shape_screen(JNIEnv *E, jobject act) {   // the whole screen's size (the bars too), before the game's thread
    if (!dm_is_c3() || !act || !g_c3_exported) return;
    jclass ca = (*E)->GetObjectClass(E, act), cp = (*E)->FindClass(E, "android/graphics/Point"); jmethodID gwm = ca ? (*E)->GetMethodID(E, ca, "getWindowManager", "()Landroid/view/WindowManager;") : NULL;
    jobject wm = gwm ? (*E)->CallObjectMethod(E, act, gwm) : NULL; if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); wm = NULL; }
    jclass cw = wm ? (*E)->FindClass(E, "android/view/WindowManager") : NULL, cd = wm ? (*E)->FindClass(E, "android/view/Display") : NULL;
    jobject d = cw ? (*E)->CallObjectMethod(E, wm, (*E)->GetMethodID(E, cw, "getDefaultDisplay", "()Landroid/view/Display;")) : NULL; if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); d = NULL; }
    jobject p = d && cp ? (*E)->NewObject(E, cp, (*E)->GetMethodID(E, cp, "<init>", "()V")) : NULL;
    if (p && cd) { (*E)->CallVoidMethod(E, d, (*E)->GetMethodID(E, cd, "getRealSize", "(Landroid/graphics/Point;)V"), p);
        if (!(*E)->ExceptionCheck(E)) { int x = (*E)->GetIntField(E, p, (*E)->GetFieldID(E, cp, "x", "I")), y = (*E)->GetIntField(E, p, (*E)->GetFieldID(E, cp, "y", "I")); if (x > 0 && y > 0) g_c3_scr = (int)(1000ll * (x > y ? x : y) / (x > y ? y : x)); } }
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    if (!g_c3_scr) LOG("[RED] [c3forma] the screen's size cannot be asked: automatic is 20:9");
}
static const int C3SLOW_X[4] = {0, 2, 5, 10};   // nx2arm-c3: the weapon menu's slow motion, how many times slower: off, 2x, 5x, 10x (settings.txt c3slowx=)
static _Atomic int g_c3slow = 3;   // (its index in C3SLOW_X)
float dm_c3_slow(void) { int l = atomic_load(&g_c3slow); return l > 0 && l < 4 ? 1.0f / (float)C3SLOW_X[l] : 0; }
int dm_c3_slow_level(void) { return atomic_load(&g_c3slow); }
// nx2arm-c3 (c3hud1/2): the HUD tab's choices, live, kept in settings.txt: the key on the minimap (0 visor, 1 cloak, 2 none), the minimap's size (0..3 = 70, 80, 90, 100 %), its place (c3hud3: 0 high, 1 the game's own: no move, no map key)
static _Atomic int g_c3sens[4] = {50, 50, 50, 50};   // the finger's look, 1..100, 50 its own speed: [0] Sensitivity, [1] Aim sensitivity (the aim key held or locked), [2] Gyro sensitivity: the phone's own turn (motion_feed), [3] the same while aiming
int dm_c3_sens(int k);
int dm_c3_sens(int k) { return atomic_load(&g_c3sens[k < 0 || k > 3 ? 0 : k]); }
static int c3_sens_fit(int v) { return v < OV_C3_SENS_MIN ? OV_C3_SENS_MIN : v > OV_C3_SENS_MAX ? OV_C3_SENS_MAX : v; }
static double c3_sens_k(int v) { return v <= 50 ? 0.1 + 0.9 * (v - 1) / 49.0 : 1.0 + (v - 50) / 50.0; }   // 1: a tenth of the speed, 50: the speed, 100: twice
static int c3_sens_old(int pct) { return c3_sens_fit((int)lround(pct <= 100 ? 1 + (pct / 100.0 - 0.1) / 0.9 * 49 : 50 + (pct - 100) / 2.0)); }   // a percent (c3sens=, the test patches of 27/12)
static _Atomic int g_c3runp;   // (c3corsa1) the Run distance slider, percent of the stick's radius; 0: never moved, env.txt's DM_RUN_AT
// (c3leva1) the user: the left stick did not feel 1:1. Its ring is drawn at 0.61 of its box, and full speed came only at the box's edge, 200 pixels from the middle against the ring's 120: a finger on the ring
// walked at 0.6. On the game's pad full speed is at the ring now; the still middle stays as wide as it was, and between the two the speed goes up evenly. The run's distance is measured apart (c3run=). A vehicle's
// steering and the menus keep the whole box. DM_C3_STICK_REACH: another part of the box, 1 as before
static _Atomic int g_cset;
static void c3_left_stick(float x, float y, float r, float *dx, float *dy) {
    static float k = 0; if (k <= 0) { const char *e = getenv("DM_C3_STICK_REACH"); k = e && atof(e) >= 0.3 && atof(e) <= 1 ? (float)atof(e) : 0.61f; }
    float m = r > 0 ? hypotf(x, y) / r : 0; if (!dm_is_c3() || atomic_load(&g_cset) != 0 || k >= 1 || m <= 0.05f) { ov_touch_stick(x, y, r, 0, dx, dy); return; }
    float v = fminf((m - 0.05f) / (k - 0.05f), 1.f); *dx = x / (m * r) * v; *dy = y / (m * r) * v;
}
int dm_c3_run_pct(void);
int dm_c3_run_pct(void) {
    int v = atomic_load(&g_c3runp); if (v > 0) return v;
    static int d; if (!d) { const char *e = getenv("DM_RUN_AT"); d = e && atof(e) > 0 ? (int)lroundf((float)atof(e) * 100) : 100; }
    return d;
}
static _Atomic int g_c3kd = 1, g_c3ka = 3;   // (c3kill1) the silent kill: distance 0 = 2 m, 1 = 3 m; angle 0 = 140 (2 m and 140: the game's own), 1 = 180, 2 = 240, 3 = 360 (read when the game opens c3/scripts.pak: from the next start)
static _Atomic int g_c3hudo = 0;   // (c3hudo1) the game's own weapon / ammo box: 0 hidden (patch4.pak's moved HUD file, as before), 1 shown (RomFS/patch/patch4_hudorig.pak is read instead); read when the game opens the pak, at its start
static _Atomic int g_c3ico = 0;   // (c3styles1) the icon style: 0 colour, 1 green; what the next start uses (the running game keeps the one it started with)
static _Atomic int g_c3hsz = 0, g_c3hpos = 1;   // the high minimap's size (0..3: 70 to 100 %); the minimap's place, 0 high, 1 where the game puts it
int dm_c3_hudsz(void) { return 70 + 10 * atomic_load(&g_c3hsz); }   // percent (loader.c c3_hud3d_obs reads it live)
static int g_c3pad0;   // (c3pad1) a controller was attached as the game started: this whole run has the game's own HUD, hints and silent kill; the player's own choices (settings.txt) are not touched. Written once, before the game's thread
int dm_c3_padstart(void); int dm_c3_padstart(void) { return g_c3pad0; }   // hle_fs.c
int dm_c3_hudpos(void) { return g_c3pad0 ? 1 : atomic_load(&g_c3hpos); }
int dm_c3_hudpos_saved(void); int dm_c3_hudpos_saved(void) { return atomic_load(&g_c3hpos); }   // the menu's row
// nx2arm-c3 (c3menu1): the menu's style rows, live; -1 until chosen: env.txt's value at the start (settings.txt keeps the choice)
static _Atomic int g_c3act = -1, g_c3hst = -1, g_c3tabst = -1, g_c3ammo = -1, g_c3ctl = -1, g_c3clk = -1; static _Atomic int g_pads;
static int envoff(const char *k) { const char *e = getenv(k); return e && !strcmp(e, "0"); }
int dm_c3_cross_off(void) { int v = atomic_load(&g_c3act); if (v < 0) { const char *e = getenv("DM_C3_CROSS"); v = e && atoi(e) > 0 ? 0 : 1; atomic_store(&g_c3act, v); } return v == 1; }   // (c3beta1) the cross (the Left, Right, Down keys) is off from the start: the Actions row (c3act=) 1 off, 0 on; the Up key (the visor) always stays
int dm_c3_act(void) { static int w = -1; if (w < 0) { const char *e = getenv("DM_C3_WHEEL"); w = e && atoi(e) > 0; } if (!w) return 0; int v = atomic_load(&g_c3act); if (v < 0) { v = envoff("DM_C3_CROSS"); atomic_store(&g_c3act, v); } return v; }   /* (c3beta1) the cross only; DM_C3_WHEEL=1 brings the old wheel back */   // 0 the cross, 1 the old wheel
int dm_c3_panels(void) __attribute__((weak));   // loader.c
static _Atomic int g_c3live;   // (c3hudvivo1) the game opened its pak with its own HUD film, and loader.c hides the weapon box's panel while a HUD of ours is chosen: the HUD row counts at once
int dm_c3_box_hidden(void); int dm_c3_box_hidden(void) { return atomic_load(&g_c3live) && !atomic_load(&g_c3hudo); }
int dm_c3_hudlive(void); int dm_c3_hudlive(void) { return atomic_load(&g_c3live); }   // gfx_vk_present.c: the row's words
static int c3_orig_now(void) { if (atomic_load(&g_c3live)) return atomic_load(&g_c3hudo) != 0; static int v = -1; if (v < 0) v = g_c3pad0 || atomic_load(&g_c3hudo) != 0; return v; }   // the game's own HUD in this run: its pak is read once, so going to it counts from the next start, and ours stays until then
static int c3_ours_off(void) { return c3_orig_now() && (g_c3pad0 || atomic_load(&g_c3hudo)); }   // chosen away from the game's own while it runs: ours come back at once, its box goes at the next start
int dm_c3_top(void) { if (c3_ours_off()) return 4; int v = atomic_load(&g_c3hst); if (v < 0) { v = envoff("DM_C3_HUD") ? 4 : envoff("DM_C3_HUD_FLAT") ? 3 : envoff("DM_C3_TAB") ? 1 : 4; atomic_store(&g_c3hst, v);   /* (c3beta1) the top HUD is off (4) from the start; the menu row or settings.txt c3top= brings a style back */ } return v; }   // (c3menu3) the Top HUD row: 0 the tab, 1 bars, 2 bars + health, 3 arcs, 4 off
int dm_c3_hstyle(void) { int v = dm_c3_top(); return v <= 2 ? 0 : v == 3 ? 1 : 2; }   // 0 flat, 1 arcs, 2 off
int dm_c3_tabst(void) { return dm_c3_top() == 0 ? 0 : 1; }   // 0 the CRYSIS 3 tab, 1 the gear
int dm_c3_ammo_on(void) { if (c3_ours_off()) return 0; int v = atomic_load(&g_c3ammo); if (v < 0) { v = envoff("DM_C3_HUD_AMMO"); atomic_store(&g_c3ammo, v); } return !v; }
int dm_c3_cloakst(void) { int v = atomic_load(&g_c3clk); if (v < 0) { v = envoff("DM_C3_CLOAK_DOT") ? 2 : 0; atomic_store(&g_c3clk, v); } return v == 1 ? 0 : v; }   // (c3clk2) the small circle (1) is gone: a saved 1 reads as the eye   // (c3menu2) the cloak key: 0 a crossed eye, 1 the small circle, 2 the theme's icon
int dm_c3_ctl_mode(void) { return 0; }   // (c3ctlauto1) always automatic: the row is gone, and a "No" saved before (beta03 started with it) would have stayed for good
int dm_c3_ctl_on(void) { int m = dm_c3_ctl_mode(); return m == 1 || (m == 0 && atomic_load(&g_pads) > 0); }   // a physical controller plays: the touch helpers are off
int dm_c3_hudsz_idx(void) { return atomic_load(&g_c3hsz); }
int dm_c3_hudorig(void) { return c3_orig_now(); }
int dm_c3_film(int); int dm_c3_film(int there) {   // hle_fs.c, as the game opens patch4.pak: 1 its own HUD film is wanted; there: that pak was found
    if (g_c3pad0 || !dm_c3_panels || !dm_c3_panels() || envoff("DM_C3_HUDLIVE")) return c3_orig_now();   // the old way: the film chosen at the start
    if (there) atomic_store(&g_c3live, 1);
    return 1;
}
int dm_c3_hudrow(void);
int dm_c3_hudrow(void) { int v = atomic_load(&g_c3hst); return atomic_load(&g_c3hudo) ? 3 : v == 1 ? 1 : v == 3 ? 2 : 0; }   // the HUD row: 0 the tab, 1 bars, 2 arcs, 3 the game's own (from the next start)
static _Atomic int g_c3arr = 1; int dm_c3_arrow_menu(void); int dm_c3_arrow_menu(void) { return atomic_load(&g_c3arr); }   // (c3scelta1) the menu's row: the bow's key held opens the four arrows, with their dots on the key (live, loader.c)
static _Atomic int g_c3hints = 1, g_c3silpop;   // (c3hints1) the game's written hints shown (0: hle_fs.c reads patch4*_nohint.pak, from the next start; the keys blink all the same); (c3silpop1) the silent kill: 0 on the melee key, 1 a knife by the fire key (live, loader.c)
int dm_c3_hints_saved(void); int dm_c3_hints_saved(void) { return atomic_load(&g_c3hints); }
int dm_c3_silpop(void); int dm_c3_silpop(void) { return atomic_load(&g_c3silpop); }
int dm_c3_kill_saved(void);
int dm_c3_kill_saved(void) { int d = atomic_load(&g_c3kd), a = atomic_load(&g_c3ka); return !d && !a ? 0 : a == 3 ? 2 : 1; }   // (c3kill3) the menu's value (live): 0 the game's own, 1 easy, 2 very easy (a pair saved by the old two rows: the nearest, unchanged until the row is pressed)
int dm_c3_kill(int *m, int *deg);
int dm_c3_kill(int *m, int *deg) {   // (c3kill1) hle_fs.c: the variant the game reads this run (the values at its first call)
    if (g_c3pad0) { *m = 2; *deg = 140; return 1; }   // (c3pad1) a controller: the game's own
    static int d = -1, a = -1; if (d < 0) { d = atomic_load(&g_c3kd); a = atomic_load(&g_c3ka); }
    *m = d ? 3 : 2; *deg = a == 3 ? 360 : a == 2 ? 240 : a == 1 ? 180 : 140; return 1;
}   // (c3hudo1) hle_fs.c and the menu
int dm_c3_icostyle_saved(void) { return atomic_load(&g_c3ico); }   // (c3styles1) the menu's row
int dm_c3_icostyle(void) { static int v = -1; if (v < 0) { v = atomic_load(&g_c3ico); if (v < 0 || v > 1) v = 0; } return v; }   // (c3styles1) the style this run started with: the pad's skin and the prompts' icons read it, once
static _Atomic int g_back_fx, g_back_fy;   // nx2arm-c3: the menus' back key's place, 1/10000 of the window (0: the default; settings.txt back_xy=)
int dm_c3_back_pos(float *fx, float *fy) { int x = atomic_load(&g_back_fx), y = atomic_load(&g_back_fy); if (!x || !y) return 0; *fx = x / 10000.f; *fy = y / 10000.f; return 1; }
static _Atomic int g_hapt = 1;   // nx2arm-c3: the touch feedback on a press (settings.txt hapt=)
int dm_hapt_on(void) { return atomic_load(&g_hapt); }
void dm_haptics_android_tap_on(int on);
static _Atomic int g_c3sw = -1;   // nx2arm-c3: the Crysis tab's switches (overlay_layout.h C3SW_*), env.txt's at the start, settings.txt c3sw= once chosen
static int c3sw_env(void) {   // the starting mask: what env.txt says (every switch on unless env.txt turns it off; the aim switch on only with DM_C3_ZL_TOGGLE=1)
    const char *e; int m = 0;
    e = getenv("DM_C3_AUTOARMOR"); if (!(e && atoi(e) <= 0)) m |= 1 << C3SW_ARMOUR;
    e = getenv("DM_C3_ZL_TOGGLE"); if (e && atoi(e)) m |= 1 << C3SW_ZL;
    e = getenv("DM_C3_BOW_AIMOFF"); if (!(e && !atoi(e))) m |= 1 << C3SW_BOW;
    e = getenv("DM_C3_WM_SLOW"); if (!(e && atof(e) <= 0)) m |= 1 << C3SW_SLOW;
    e = getenv("DM_C3_SWIPE"); if (e && atoi(e)) m |= 1 << C3SW_SWIPE;   // (c3beta1) the swipe wheel on the aim key is off from the start (the old wheel is gone); DM_C3_SWIPE=1 brings it back
    e = getenv("DM_C3_PRESS_RING"); if (!(e && !atoi(e))) m |= 1 << C3SW_RING;
    e = getenv("DM_C3_FIXEDUSE"); if (!(e && !strcmp(e, "0"))) m |= 1 << C3SW_USEFIX;
    e = getenv("DM_C3_DLOOK"); if (!(e && !atoi(e))) m |= 1 << C3SW_DLOOK;   // (c3dlook4) Direct look on from the start; DM_C3_DLOOK=0 starts it off
    return m;
}
int dm_c3_sw(int bit) { int m = atomic_load(&g_c3sw); if (m < 0) { m = c3sw_env(); atomic_store(&g_c3sw, m); }
    if ((bit == C3SW_ARMOUR || bit == C3SW_ZL || bit == C3SW_BOW || bit == C3SW_SLOW || bit == C3SW_SWIPE || bit == C3SW_HAND) && dm_c3_ctl_on()) return 0;   // (c3menu1) a physical controller: the touch helpers off
    if (bit == C3SW_HAND) return 1; if (bit == C3SW_USERING || bit == C3SW_USEKEY) return 0;   // (c3use2026-12-18) one hand for every action, always; the USE button only pop-up or fixed (the circle and the key are gone)
    return bit >= 0 && bit < C3SW_N && (m >> bit & 1); }
static _Atomic int g_ui_it;   // nx2arm-c3: the menu in Italian (settings.txt lang_it=1), English by default
static _Atomic int g_c3_italian, g_c3_advanced;   // (c3lang2) italian=1: the Language row shows (English only otherwise); advanced=1: the app's Advanced button; both kept by settings_save
int dm_menu_lang_available(void) { return atomic_load(&g_c3_italian) != 0; }
static _Atomic int g_set_labels = -1;   // a controller's face buttons by their label (1) or their position (0); -1: as env.txt says (pad_labels)
// the player's own layout (overlay_layout.h dm_overlay_custom): [0] the saved one (settings.txt ui= rows), [1] the layout editor's while it is open; per layout
// and control: x + 1, y + 1 in 1/10000 of the window's width and height (0 = the layout's place), the size factor in 1/1000 (0 = 1), 1 when hidden
#define CUST_K 4
// (patch-c3ctx3, NxBridge) one such layout per context set: 0 the game's (settings.txt ui=), 1 menus, 2 the weapon menu, 3 films / death (ui@menu=, ui@arma=, ui@film=);
// g_cust is the set in use (g_cset: loader.c dm_c3_ctx_set, kept while nx2Arm's menu is open). A context's control with no place of its own takes the game's
#define CSETS 5   // (c3auto) 4: the vehicle pad (ui@auto=)
static _Atomic int g_custs[CSETS][2][2][DM_AOV_N][CUST_K], g_cust_ver, g_edit, g_cset;
#define g_cust (g_custs[atomic_load(&g_cset)])
static const char *const CSET_NAMES[CSETS] = {"", "menu", "arma", "armat", "auto"};
static const char *const LAYOUT_NAMES[2] = {"tablet", "phone"};
static int ctl_named(const char *n) { for (int i = 0; i < OV_N; i++) if (!strcmp(OV_LAYOUTS[0][i].name, n)) return i; return -1; }
// patch-c3wsel1/wsel2 (NxBridge, Crysis 3): the wheel's icons are the player's choice, in 6 fixed places (clockwise from the top; a place can stay empty).
// g_whl[0] the saved ones (settings.txt wheel=<control or ->,... six), [1] the layout editor's while it is open; each control index + 1, 0 = empty. A control
// in the wheel is not on the game's pad (dm_overlay_hidden); taken out, it comes back. With no wheel= line: the five of before (visore, menu armi, modo fuoco,
// nanovisione, granata) in the first five places
static _Atomic int g_whl[2][OV_C3_WHEEL_N];
static int whl_slot(int e, int ctl) { for (int k = 0; k < OV_C3_WHEEL_N; k++) if (atomic_load(&g_whl[e][k]) == ctl + 1) return k; return -1; }
static int whl_has(int e, int ctl) { return ctl >= 0 && whl_slot(e, ctl) >= 0; }
static int whl_count(int e) { int n = 0; for (int k = 0; k < OV_C3_WHEEL_N; k++) if (atomic_load(&g_whl[e][k])) n++; return n; }
static int c3_visor_on_map(void);
int dm_overlay_hidden(int layout, int ctl);
static int whl_on_map(int ctl) {   // the user: the visor already on the minimap is not in the cross too. Its place there stays saved: with the map down, or the visor off it, it is back. Hidden by the player, the map shows no key: then the cross keeps it
    return ctl >= 0 && ctl < OV_N && !atomic_load(&g_edit) && OV_LAYOUTS[0][ctl].kind == OV_BUTTON && OV_LAYOUTS[0][ctl].btn == DM_BTN_UP && c3_visor_on_map() && !dm_overlay_hidden(dm_overlay_layout(), ctl);
}
int dm_c3_wheel_items(int *out) {   // the wheel's 6 places (the editor's while it is open), clockwise from the top: a control, or -1 empty; returns 6 (gfx_vk_present.c draws them)
    int e = atomic_load(&g_edit) ? 1 : 0;
    for (int k = 0; k < OV_C3_WHEEL_N; k++) { int v = atomic_load(&g_whl[e][k]); out[k] = v > 0 && v <= OV_N && !whl_on_map(v - 1) ? v - 1 : -1; }
    return OV_C3_WHEEL_N;
}
static void whl_default(void) {
    static const char *const d[] = {"dpad_up", "weaponmenu", "dpad_left", "nightvis"}; int n = 0;   // (patch-c3swipe1: 4 places; granata back on the pad)
    for (int k = 0; k < OV_C3_WHEEL_N; k++) atomic_store(&g_whl[0][k], 0);
    for (unsigned k = 0; k < sizeof d / sizeof *d && n < OV_C3_WHEEL_N; k++) { int c = ctl_named(d[k]); if (c >= 0) atomic_store(&g_whl[0][n++], c + 1); }
}
int dm_opmode(void); void dm_set_opmode(int m);   // hle_oe.c: 0 handheld, 1 docked; a change reaches the game as the Switch's operation mode notification
// ---- the frame rate counter's options (overlay_layout.h fpso_*): settings.txt fps_rows (a bit a row: 1 FPS, 2 SOC, 4 BAT, 8 driver, 16 graph), fps_pos (0 top left, 1 top right,
// 2 bottom left, 3 bottom right), fps_colour (0 white, 1 yellow, 2 green, 3 cyan, 4 magenta), fps_outline (0 box, 1 none, 2 thin, 3 medium, 4 thick), fps_size (0 small,
// 1 normal, 2 large, 3 extra large). A value out of range is the default. g_fps_ver counts the changes (dm_menu_state: the panel is drawn again)
static _Atomic int g_fps_opts = FPSO_DEFAULT, g_fps_ver;
// FPS_OPTS_BEGIN
static int fps_opt_parse(const char *line) {   // one settings.txt line: 1 when it was one of the counter's
    int v, o = atomic_load(&g_fps_opts), r = fpso_rows(o), p = fpso_pos(o), c = fpso_colour(o), l = fpso_outline(o), z = fpso_size(o);
    if (sscanf(line, "fps_rows=%d", &v) == 1) r = v >= 0 && v <= FPSO_ALL ? v : FPSO_ROWS_DEFAULT;
    else if (sscanf(line, "fps_pos=%d", &v) == 1) p = v >= 0 && v < FPSO_POS_N ? v : FPSO_TL;
    else if (sscanf(line, "fps_colour=%d", &v) == 1) c = v >= 0 && v < FPSO_COLOUR_N ? v : FPSO_WHITE;
    else if (sscanf(line, "fps_outline=%d", &v) == 1) l = v >= 0 && v < FPSO_OUTLINE_N ? v : FPSO_BOX;
    else if (sscanf(line, "fps_size=%d", &v) == 1) z = v >= 0 && v < FPSO_SIZE_N ? v : FPSO_NORMAL;
    else return 0;
    atomic_store(&g_fps_opts, fpso_pack(r, p, c, l, z)); return 1;
}
static void fps_opt_write(FILE *f) {   // (all five keys: a file without them is the default)
    int o = atomic_load(&g_fps_opts);
    fprintf(f, "fps_rows=%d\nfps_pos=%d\nfps_colour=%d\nfps_outline=%d\nfps_size=%d\n", fpso_rows(o), fpso_pos(o), fpso_colour(o), fpso_outline(o), fpso_size(o));
}
static int fps_opt_press(int item) {   // a menu item of the Counter or Style tab: 1 when it changed an option
    int o = atomic_load(&g_fps_opts), n = fpso_step(o, item);
    if (n == o) return 0;
    atomic_store(&g_fps_opts, n); atomic_fetch_add(&g_fps_ver, 1); return 1;
}
// FPS_OPTS_END
int dm_fps_opts(void) { return atomic_load(&g_fps_opts); }   // gfx_vk_present.c: the counter's options, packed (fpso_*)
// (c3loghi1) the makers' logos at the start. Our port writes two lines into the game's nx.cfg that skip them (porter/mods/<title ID>/mods.json); on: the two lines go and the file is as the game has it, off: they are there.
// Read once by the game at its start. Written beside it first, then put in its place; nothing changes when it is already so
static void c3_intro_cfg(const char *rf, int on) {
    static const char *const K[2] = {"g_skipIntro", "sys_intromoviesduringinit"}, *const V[2] = {"1", "0"}; static char in[16384], out[17000]; char p[700], t[710];
    snprintf(p, sizeof p, "%s/engine/config/nx.cfg", rf); snprintf(t, sizeof t, "%s.new", p);
    FILE *f = fopen(p, "rb"); if (!f) { LOG("[c3intro] %s cannot be read: the start stays as it is", p); return; }
    size_t n = fread(in, 1, sizeof in - 1, f); fclose(f); if (!n || n == sizeof in - 1) return; in[n] = 0;
    size_t o = 0; const char *nl = strstr(in, "\r\n") ? "\r\n" : "\n";
    for (const char *s = in; *s; ) { const char *e = strchr(s, '\n'); size_t l = e ? (size_t)(e - s) + 1 : strlen(s); const char *w = s; while (*w == ' ' || *w == '\t') w++; int ours = 0;
        for (int k = 0; k < 2; k++) { size_t kl = strlen(K[k]); if (!strncmp(w, K[k], kl) && (w[kl] == ' ' || w[kl] == '=' || w[kl] == '\t')) ours = 1; }
        if (!ours) { memcpy(out + o, s, l); o += l; } s += l; }
    if (!on) { if (o && out[o - 1] != '\n') o += (size_t)snprintf(out + o, 4, "%s", nl); for (int k = 0; k < 2; k++) o += (size_t)snprintf(out + o, 64, "%s = %s%s", K[k], V[k], nl); }
    int same = o == n && !memcmp(in, out, n), ok = same;
    if (!same && (f = fopen(t, "wb"))) { ok = fwrite(out, 1, o, f) == o; ok = !fclose(f) && ok; ok = ok && !rename(t, p); if (!ok) remove(t); }
    LOG("[c3intro] the makers' logos at the start: %s%s", on ? "on, as the game has them" : "skipped", !ok ? " [RED] (nx.cfg could not be written: as the last time)" : same ? "" : " (nx.cfg changed)");
}
static _Atomic int g_c3intro = 1; int dm_c3_intro(void); int dm_c3_intro(void) { return atomic_load(&g_c3intro); }   // settings.txt c3intro=: the logos shown, read at the start
static int g_cfg_low;   // 1 when this start loaded the quality set of 60 / 60 Low (nx.cfg.low), 0 for the 30 profile's (nx.cfg.full)
static int profile_wants_low(void) { return 0; }   // nx2arm-c3: always the full quality set (Low broke the sky); no profile asks for a restart
__attribute__((unused)) static int profile_wants_low_upstream(void) { const char *pe = getenv("DM_FPS_PIN"), *de = getenv("DM_DYN_SCALE"); int pin = pe ? atoi(pe) : 0, dyn = de && de[0] && strcmp(de, "0") != 0; return (pin != 30 && pin != 0) || (pin == 30 && dyn); }   // 30 keeps the full set; 30 Low, 40, 60 and 60 Low the low one
int dm_profile_restart(void) { return profile_wants_low() != (g_cfg_low != 0); }   // gfx_vk_present.c: the profile row asks for a restart
static void settings_load(void) {
    char p[600]; snprintf(p, sizeof p, "%s/settings.txt", g_root); FILE *f = fopen(p, "r"); char line[256]; int seen_overlay = 0, seen_wheel = 0;
    { const char *e = getenv("DM_FPS_TARGET"); int v = e ? atoi(e) : 0; atomic_store(&g_set_fps_tgt, v == 60 || v == 30 ? v : 0); }   // the row shows what is in effect (env.txt's, until the player chooses)
    { const char *e = getenv("DM_FPS_PIN"); int v = e ? atoi(e) : 0; atomic_store(&g_set_fps_pin, v == 60 || v == 40 || v == 30 ? v : 0); }   // the row shows what is in effect (env.txt's, until the player chooses)
    { const char *e = getenv("DM_VK_STRETCH"); atomic_store(&g_set_stretch, e && strcmp(e, "0") != 0); }   // the row shows what is in effect (env.txt's, until the player chooses)
    { const char *e = getenv("DM_GPU_TURBO"); atomic_store(&g_set_gpu_turbo, e && strcmp(e, "0") != 0); }
    while (f && fgets(line, sizeof line, f)) { int v; if (sscanf(line, "overlay=%d", &v) == 1) { atomic_store(&g_set_overlay, v != 0); seen_overlay = 1; } else if (sscanf(line, "rumble=%d", &v) == 1) atomic_store(&g_set_rumble, v != 0);
        else if (sscanf(line, "fps=%d", &v) == 1) atomic_store(&g_set_fps, v != 0);
        else if (fps_opt_parse(line)) {}
        else if (sscanf(line, "framegen=%d", &v) == 1) atomic_store(&g_set_framegen, v != 0);
        else if (sscanf(line, "framegen_target=%d", &v) == 1) atomic_store(&g_set_fg_target, v == 0 || v == 90 ? 0 : 60);   // legacy 90 FPS target migrates to No limit
        else if (sscanf(line, "sr=%d", &v) == 1) atomic_store(&g_set_sr, v != 0);
        else if (sscanf(line, "stretch=%d", &v) == 1) atomic_store(&g_set_stretch, v != 0);
        else if (sscanf(line, "sharpness=%d", &v) == 1) atomic_store(&g_set_sharp, v < 0 ? 0 : v > 100 ? 100 : v / 25 * 25);
        else if (sscanf(line, "docked=%d", &v) == 1) setenv("DM_OPMODE", v ? "1" : "0", 1);   // over env.txt's: the host reads it once, at its first query
        else if (sscanf(line, "fps_target=%d", &v) == 1) { atomic_store(&g_set_fps_tgt, v == 60 || v == 30 ? v : 0); if (v) setenv("DM_FPS_TARGET", v == 60 ? "60" : "30", 1); else unsetenv("DM_FPS_TARGET"); }   // over env.txt's, as docked
        else if (sscanf(line, "fps_pin=%d", &v) == 1) { int n = v == 60 || v == 40 || v == 30 ? v : 0; atomic_store(&g_set_fps_pin, n); if (n) setenv("DM_FPS_PIN", n == 60 ? "60" : n == 40 ? "40" : "30", 1); else unsetenv("DM_FPS_PIN"); }   // over env.txt's, as fps_target
        else if (sscanf(line, "dyn=%d", &v) == 1) { (void)v; unsetenv("DM_DYN_SCALE"); }   // nx2arm-c3: the dynamic resolution always starts off (the menu's switch, live); settings.txt's dyn=1 from a game where it was on brought it back as "high" at 60's budget: a quarter of the picture and stutter
        else if (sscanf(line, "gpu_turbo=%d", &v) == 1) { atomic_store(&g_set_gpu_turbo, v != 0); if (v) setenv("DM_GPU_TURBO", "1", 1); else unsetenv("DM_GPU_TURBO"); }   // over env.txt's
        else if (sscanf(line, "motion=%d", &v) == 1) { atomic_store(&g_motion_on, v != 0); setenv("DM_MOTION", v ? "1" : "0", 1); }   // over env.txt's and the app's per-game setting (shake_start reads it at the input thread's start)
        else if (sscanf(line, "opacity=%d", &v) == 1) atomic_store(&g_set_opacity, v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v);
        else if (sscanf(line, "grid=%d", &v) == 1) atomic_store(&g_set_grid, v != 0);
        else if (sscanf(line, "stick_zone=%d", &v) == 1) atomic_store(&g_set_zone, v != 0);
        else if (sscanf(line, "labels=%d", &v) == 1) atomic_store(&g_set_labels, v != 0);
        else if (sscanf(line, "lang_it=%d", &v) == 1) atomic_store(&g_ui_it, v != 0);   // nx2arm-c3
        else if (sscanf(line, "italian=%d", &v) == 1) atomic_store(&g_c3_italian, v != 0);   // (c3lang2)
        else if (sscanf(line, "advanced=%d", &v) == 1) atomic_store(&g_c3_advanced, v != 0);   // (c3lang2)
        else if (sscanf(line, "aspect=%d", &v) == 1) { g_c3shape_old = v == 1 || v == 2 ? v : 0; atomic_store(&g_c3_aspect, g_c3shape_old); }   // nx2arm-c3 (written by the start page only)
        else if (sscanf(line, "c3shape=%d", &v) == 1 && v >= 0 && v < 4) atomic_store(&g_c3shape, v);   // (c3forma1)
        else if (!strncmp(line, "back_xy=", 8)) { int a = 0, b = 0; if (sscanf(line + 8, "%d,%d", &a, &b) == 2) { atomic_store(&g_back_fx, a); atomic_store(&g_back_fy, b); } }   // nx2arm-c3
        else if (sscanf(line, "c3slowx=%d", &v) == 1) { int l = v == 3 ? 1 : 0; for (int k = 0; k < 4; k++) if (C3SLOW_X[k] == v) l = k; atomic_store(&g_c3slow, l); }   // nx2arm-c3
        else if (sscanf(line, "hapt=%d", &v) == 1) { atomic_store(&g_hapt, v != 0); dm_haptics_android_tap_on(v != 0); }   // nx2arm-c3
        else if (!strncmp(line, "tst_", 4) && strchr(line, '=')) {   // nx2arm-c3: a Tests row (tst_DM_X=0/1): no longer read (the Tests tab is gone: env.txt decides)
            if (0) { char k[64]; int n = (int)(strchr(line, '=') - line) - 4; if (n > 0 && n < (int)sizeof k) { memcpy(k, line + 4, n); k[n] = 0; for (int t = 0; t < 4; t++) if (!strcmp(k, OVM_T_ENV[t])) setenv(k, atoi(strchr(line, '=') + 1) ? "1" : "0", 1); } } }
        else if (sscanf(line, "c3sw=%d", &v) == 1 && v >= 0) atomic_store(&g_c3sw, v & ((1 << C3SW_N) - 1));   // nx2arm-c3
        else if (sscanf(line, "c3mapkey=%d", &v) == 1 && v >= 0 && v < 3) { /* (c3beta1) the key on the map is always the visor (0): no row, the saved value is ignored */ }   // nx2arm-c3 (c3hud1)
        else if (!strncmp(line, "c3map=", 6)) { int p; if (sscanf(line + 6, "%d", &p) == 1 && p >= 0 && p < 2) atomic_store(&g_c3hpos, p); }   // (c3mapkeep1) the minimap's place as the player left it; a line of its own, since the c3hudpos= of the builds before was not the player's choice. The second number (the key on it) is no longer used: high, it always opens the visor
        else if (sscanf(line, "c3run=%d", &v) == 1 && v >= OV_C3_RUN_MIN && v <= 400) atomic_store(&g_c3runp, v >= OV_C3_RUN_MAX ? OV_C3_RUN_MAX : (v + 25) / 50 * 50);   // (c3corsa1)
        else if (sscanf(line, "c3sens=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[0], c3_sens_old(v));
        else if (sscanf(line, "c3look=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[0], c3_sens_fit(v));
        else if (sscanf(line, "c3looka=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[1], c3_sens_fit(v));
        else if (sscanf(line, "c3gyro=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[2], c3_sens_fit(v));
        else if (sscanf(line, "c3gyroa=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[3], c3_sens_fit(v));
        else if (sscanf(line, "c3sensa=%d", &v) == 1 && v > 0) atomic_store(&g_c3sens[1], c3_sens_old(v));
        else if (sscanf(line, "c3hudsz=%d", &v) == 1 && v >= 0 && v < 4) atomic_store(&g_c3hsz, v);
        else if (sscanf(line, "c3icons=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3ico, v);
        else if (!strncmp(line, "c3dlr=", 6)) { double ry = 0, rp = 0; void dm_c3_dlook_set_ratios(double, double); if (sscanf(line + 6, "%lf,%lf", &ry, &rp) == 2) dm_c3_dlook_set_ratios(ry, rp); }   // (c3dlook5) the direct look's learnt ratios
        else if (sscanf(line, "c3hints=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3hints, v);   // (c3hints1)
        else if (sscanf(line, "c3arr=%d", &v) == 1) atomic_store(&g_c3arr, v != 0);   // (c3scelta1)
        else if (sscanf(line, "c3silpop=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3silpop, v);   // (c3silpop1)
        else if (sscanf(line, "c3hudorig=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3hudo, v);   // (c3hudo1)
        else if (sscanf(line, "c3kd=%d", &v) == 1 && (v == 2 || v == 3)) atomic_store(&g_c3kd, v == 3);   // (c3kill1) metres, as the app's rows wrote them
        else if (sscanf(line, "c3ka=%d", &v) == 1 && (v == 140 || v == 180 || v == 240 || v == 360)) atomic_store(&g_c3ka, v == 360 ? 3 : v == 140 ? 0 : 2);   // (180 is gone: 240)
        else if (sscanf(line, "c3hudpos=%d", &v) == 1 && v >= 0) { /* (c3beta1) the saved place is ignored: the minimap stays down */ }
        else if (sscanf(line, "c3act=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3act, v);   // (c3menu1)
        else if (sscanf(line, "c3top=%d", &v) == 1 && v >= 0 && v < 5) atomic_store(&g_c3hst, v);   // (c3menu3: the Top HUD row; c3menu1's c3hst / c3tabst are not read)
        else if (sscanf(line, "c3ammo=%d", &v) == 1 && v >= 0 && v < 2) atomic_store(&g_c3ammo, v);
        else if (sscanf(line, "c3ctl=%d", &v) == 1 && v >= 0 && v < 3) atomic_store(&g_c3ctl, v);
        else if (sscanf(line, "c3clk=%d", &v) == 1 && v >= 0 && v < 3) atomic_store(&g_c3clk, v);   // (c3menu2)   // (c3hud3: 0 high, 1 the game's own; the older middle / low / original read as the game's own)
        else if (!strncmp(line, "wheel=", 6)) {   // (patch-c3wsel1) wheel=<control>,<control>,... (empty: none)
            seen_wheel = 1; int n = 0; for (int k = 0; k < OV_C3_WHEEL_N; k++) atomic_store(&g_whl[0][k], 0);
            for (char *q = line + 6; *q && n < OV_C3_WHEEL_N; ) {
                char nm[32]; int len = 0; while (*q == ',' || *q == ' ') q++;
                while (q[len] && q[len] != ',' && q[len] != '\n' && q[len] != '\r' && q[len] != ' ') len++;
                if (!len) break;
                if (len < (int)sizeof nm) { memcpy(nm, q, (size_t)len); nm[len] = 0; int c = ctl_named(nm);   // ("-" or an unknown name: the place stays empty)
                    if (c >= 0 && ov_c3_wheel_can(&OV_LAYOUTS[0][c]) && !whl_has(0, c)) atomic_store(&g_whl[0][n], c + 1); }
                n++; q += len;
            }
        }
        else if (!strncmp(line, "ui=", 3)) {   // ui=<layout>,<control>,<x>,<y>,<size>[,<hidden>]: x, y in 1/10000 of the window (-1 the layout's place), size in 1/1000
            char lay[16], name[32]; int x, y, z, hid = 0, l, i;
            if (sscanf(line + 3, "%15[^,],%31[^,],%d,%d,%d,%d", lay, name, &x, &y, &z, &hid) < 5 || (i = ctl_named(name)) < 0) continue;
            for (l = 0; l < 2 && strcmp(lay, LAYOUT_NAMES[l]); l++) {}
            if (l == 2) continue;
            if (x >= 0 && x <= 10000 && y >= 0 && y <= 10000) { atomic_store(&g_custs[0][0][l][i][0], x + 1); atomic_store(&g_custs[0][0][l][i][1], y + 1); }
            if (z >= OVE_SCALE_MIN * 1000 && z <= OVE_SCALE_MAX * 1000) atomic_store(&g_custs[0][0][l][i][2], z);
            if (hid == 1 && OV_LAYOUTS[l][i].kind != OV_MENU) atomic_store(&g_custs[0][0][l][i][3], 1);
        } else if (!strncmp(line, "ui@", 3)) {   // (patch-c3ctx3) ui@<set>=<layout>,<control>,<x>,<y>,<size>[,<hidden>]: a context set's own place
            char setn[16], lay[16], name[32]; int x, y, z, hid = 0, l, i, k;
            if (sscanf(line + 3, "%15[^=]=%15[^,],%31[^,],%d,%d,%d,%d", setn, lay, name, &x, &y, &z, &hid) < 6 || (i = ctl_named(name)) < 0) continue;
            for (k = 1; k < CSETS && strcmp(setn, CSET_NAMES[k]); k++) {}
            for (l = 0; l < 2 && strcmp(lay, LAYOUT_NAMES[l]); l++) {}
            if (k == CSETS || l == 2) continue;
            if (x >= 0 && x <= 10000 && y >= 0 && y <= 10000) { atomic_store(&g_custs[k][0][l][i][0], x + 1); atomic_store(&g_custs[k][0][l][i][1], y + 1); }
            if (z >= OVE_SCALE_MIN * 1000 && z <= OVE_SCALE_MAX * 1000) atomic_store(&g_custs[k][0][l][i][2], z);
            if (hid == 1 && OV_LAYOUTS[l][i].kind != OV_MENU) atomic_store(&g_custs[k][0][l][i][3], 1);
        } else if (sscanf(line, "menu_x=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_custs[0][0][l][m][0], v + 1); }   // before
        else if (sscanf(line, "menu_y=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_custs[0][0][l][m][1], v + 1); }   // the editor
    }
    {   // the engine's quality set for this start: the 30 profile keeps nx.cfg.full, 60 and 60 Low nx.cfg.low (the cvars are read once at launch: a change of profile across the two asks for a restart)
        const char *rf = getenv("DM_ROMFS"), *pe = getenv("DM_FPS_PIN"); (void)pe; g_cfg_low = profile_wants_low();
        if (rf && rf[0]) { char src[700], dst[700]; snprintf(src, sizeof src, "%s/engine/config/nx.cfg.%s", rf, g_cfg_low ? "low" : "full"); snprintf(dst, sizeof dst, "%s/engine/config/nx.cfg", rf);
            FILE *a = fopen(src, "rb"); if (a) { static char buf[16384]; size_t n = fread(buf, 1, sizeof buf, a); fclose(a); if (n > 0 && n < sizeof buf) { FILE *b = fopen(dst, "wb"); if (b) { fwrite(buf, 1, n, b); fclose(b); } } } }
    }
    if (f) fclose(f);
    {   // the user: A, B, X and Y of the menus' pad and of the suit's touched at their corners, or stood unevenly: one size, one distance (porter/mods/<title ID>/settings.txt has the same). Only where the four are still at the old starting places: a pad the player arranged stays
        static const char *const nm[4] = {"a", "b", "x", "y"}; static const int was[2][4][3] = {{{9225, 3500, 850}, {8775, 4500, 850}, {8775, 2500, 800}, {8325, 3500, 800}}, {{9256, 3455, 850}, {8777, 4802, 850}, {8823, 2059, 800}, {8298, 3201, 800}}},
            now[4][2] = {{9338, 3889}, {8775, 5139}, {8775, 2639}, {8212, 3889}};
        for (int q = 0; dm_is_c3() && q < 2; q++) { int st = q ? 3 : 1, same = 1, c[4];
            for (int i = 0; i < 4; i++) { c[i] = ctl_named(nm[i]); if (c[i] < 0) { same = 0; break; } _Atomic int *g = g_custs[st][0][1][c[i]]; if (atomic_load(&g[0]) != was[q][i][0] + 1 || atomic_load(&g[1]) != was[q][i][1] + 1 || atomic_load(&g[2]) != was[q][i][2]) same = 0; }
            if (same) for (int i = 0; i < 4; i++) { _Atomic int *g = g_custs[st][0][1][c[i]]; atomic_store(&g[0], now[i][0] + 1); atomic_store(&g[1], now[i][1] + 1); atomic_store(&g[2], 850); } }
    }
    {   // nx2arm-c3: the suit menu's pad (set 3, ui@armat=) starts as a copy of the menus' pad (set 1) with the - shown, until it has lines of its own
        int own = 0, mi = ctl_named("minus");
        for (int l = 0; l < 2 && !own; l++) for (int i = 0; i < OV_N && !own; i++) for (int k = 0; k < CUST_K; k++) if (atomic_load(&g_custs[3][0][l][i][k])) { own = 1; break; }
        if (!own) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) {
            for (int k = 0; k < CUST_K; k++) atomic_store(&g_custs[3][0][l][i][k], atomic_load(&g_custs[1][0][l][i][k]));
            if (i == mi) atomic_store(&g_custs[3][0][l][i][3], 0);
        }
    }
    if (!seen_wheel) whl_default();   // (patch-c3wsel1)
    // A touch-only game's profile (DM_TOUCH): until the player sets Show gamepad themselves, the game starts with the gamepad hidden, so with dm_overlay_visible() == 2
    // every touch goes to the game's touch screen and only the menu button answers. The player's own switch is saved and wins on the next start.
    if (!seen_overlay) { const char *e = getenv("DM_TOUCH"); if (e && atoi(e)) atomic_store(&g_set_overlay, 0); }
    if (dm_is_c3()) {   // one choice, no row (v1.0.0): the Nanosuit look, a key each to jump and to crouch, the classic cloak icon. The other ones' saved values are not used
        int m = atomic_load(&g_c3sw); if (m < 0) m = c3sw_env();
        atomic_store(&g_c3sw, (m & ~(1 << C3SW_USERING | 1 << C3SW_USEKEY | 1 << C3SW_JCTS)) | 1 << C3SW_JCOFF);
        atomic_store(&g_c3ico, 1); atomic_store(&g_c3clk, 2); atomic_store(&g_c3ammo, 0); atomic_store(&g_c3hsz, 1);   // and our ammo count always in the centre, the high minimap at 80%
        if (!(atomic_load(&g_c3sw) >> C3SW_SLOW & 1)) atomic_store(&g_c3slow, 0);   // (a new port: the switch off with 5x saved beside it; the row said 5x, the start page Original)
        int h = atomic_load(&g_c3hst); if (h == 4) atomic_store(&g_c3hudo, 1); atomic_store(&g_c3hst, h == 2 ? 1 : h == 1 || h == 3 ? h : 0);   // the HUD row has no Off (the game's own instead) and no Bars + health (bars)
    }
}
static void settings_save(void) {
    char p[600], tmp[610]; snprintf(p, sizeof p, "%s/settings.txt", g_root); snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w"); if (!f) { LOG("[RED] cannot write %s", tmp); return; }
    fprintf(f, "overlay=%d\nrumble=%d\ndocked=%d\nfps=%d\nsr=%d\nstretch=%d\nsharpness=%d\nopacity=%d\ngrid=%d\nstick_zone=%d\nfps_target=%d\nfps_pin=%d\ngpu_turbo=%d\nmotion=%d\ndyn=%d\n", atomic_load(&g_set_overlay), atomic_load(&g_set_rumble), dm_opmode() != 0,
            atomic_load(&g_set_fps), atomic_load(&g_set_sr), atomic_load(&g_set_stretch), atomic_load(&g_set_sharp), atomic_load(&g_set_opacity), atomic_load(&g_set_grid), atomic_load(&g_set_zone),
            atomic_load(&g_set_fps_tgt), atomic_load(&g_set_fps_pin), atomic_load(&g_set_gpu_turbo), atomic_load(&g_motion_on), getenv("DM_DYN_SCALE") && getenv("DM_DYN_SCALE")[0] && strcmp(getenv("DM_DYN_SCALE"), "0") != 0);
    fps_opt_write(f);
    if (atomic_load(&g_set_labels) >= 0) fprintf(f, "labels=%d\n", atomic_load(&g_set_labels));
    fprintf(f, "lang_it=%d\n", atomic_load(&g_ui_it));   // nx2arm-c3
    if (atomic_load(&g_c3_italian)) fprintf(f, "italian=1\n");   // (c3lang2) the player's own switches, written back as they were
    if (atomic_load(&g_c3_advanced)) fprintf(f, "advanced=1\n");
    fprintf(f, "hapt=%d\naspect=%d\nc3slowx=%d\n", atomic_load(&g_hapt), g_c3shape_old, C3SLOW_X[atomic_load(&g_c3slow) & 3]);
    if (atomic_load(&g_c3shape) >= 0) fprintf(f, "c3shape=%d\n", atomic_load(&g_c3shape));   // (c3forma1) only once chosen
    if (atomic_load(&g_back_fx)) fprintf(f, "back_xy=%d,%d\n", atomic_load(&g_back_fx), atomic_load(&g_back_fy));   // nx2arm-c3   // nx2arm-c3
    if (atomic_load(&g_c3sw) >= 0) fprintf(f, "c3sw=%d\n", atomic_load(&g_c3sw));   // nx2arm-c3
    fprintf(f, "c3kd=%d\nc3ka=%d\n", atomic_load(&g_c3kd) ? 3 : 2, atomic_load(&g_c3ka) == 3 ? 360 : atomic_load(&g_c3ka) == 2 ? 240 : atomic_load(&g_c3ka) == 1 ? 180 : 140);   // (c3kill1)
    { double ry, rp; int dm_c3_dlook_ratios(double *, double *); if (dm_c3_dlook_ratios(&ry, &rp)) fprintf(f, "c3dlr=%.4f,%.4f\n", ry, rp); }   // (c3dlook5)
    for (int k = 0; k < 4; k++) if (atomic_load(&g_c3sens[k]) != 50) fprintf(f, k == 3 ? "c3gyroa=%d\n" : k == 2 ? "c3gyro=%d\n" : k ? "c3looka=%d\n" : "c3look=%d\n", atomic_load(&g_c3sens[k]));   // only once moved
    if (atomic_load(&g_c3runp) > 0) fprintf(f, "c3run=%d\n", atomic_load(&g_c3runp));   // (c3corsa1) only once moved
    fprintf(f, "c3hints=%d\nc3silpop=%d\nc3arr=%d\n", atomic_load(&g_c3hints), atomic_load(&g_c3silpop), atomic_load(&g_c3arr));
    fprintf(f, "c3map=%d,0\n", atomic_load(&g_c3hpos));   // (c3mapkeep1)
    fprintf(f, "c3hudsz=%d\nc3hudpos=%d\nc3icons=%d\nc3hudorig=%d\n", atomic_load(&g_c3hsz), atomic_load(&g_c3hpos), atomic_load(&g_c3ico), atomic_load(&g_c3hudo));
    { int a = atomic_load(&g_c3act), h = atomic_load(&g_c3hst), t = atomic_load(&g_c3tabst), m = atomic_load(&g_c3ammo), c = atomic_load(&g_c3ctl);   // (c3menu1) only once chosen
      if (a >= 0) fprintf(f, "c3act=%d\n", a); if (h >= 0) fprintf(f, "c3top=%d\n", h); (void)t; if (m >= 0) fprintf(f, "c3ammo=%d\n", m); if (c >= 0) fprintf(f, "c3ctl=%d\n", c); if (atomic_load(&g_c3clk) >= 0) fprintf(f, "c3clk=%d\n", atomic_load(&g_c3clk)); }   // nx2arm-c3 (c3hud1)
    // (nx2arm-c3: the Tests rows tst_ are no longer written: env.txt decides)
    fprintf(f, "framegen=%d\nframegen_target=%d\n", atomic_load(&g_set_framegen), atomic_load(&g_set_fg_target));
    fprintf(f, "wheel=");   // (patch-c3wsel1) the wheel's controls, clockwise from the top
    for (int k = 0; k < OV_C3_WHEEL_N; k++) { int v = atomic_load(&g_whl[0][k]); fprintf(f, "%s%s", k ? "," : "", v > 0 && v <= OV_N ? OV_LAYOUTS[0][v - 1].name : "-"); }   // (wsel2: "-" an empty place)
    fprintf(f, "\n");
    for (int k = 0; k < CSETS; k++) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) {   // (patch-c3ctx3: the context sets too, as ui@<set>=)
        _Atomic int *c = g_custs[k][0][l][i]; int x = atomic_load(&c[0]), y = atomic_load(&c[1]), z = atomic_load(&c[2]), hid = atomic_load(&c[3]);
        if (!((x && y) || z || hid)) continue;
        if (k) fprintf(f, "ui@%s=", CSET_NAMES[k]); else fprintf(f, "ui=");
        fprintf(f, "%s,%s,%d,%d,%d,%d\n", LAYOUT_NAMES[l], OV_LAYOUTS[0][i].name, x && y ? x - 1 : -1, x && y ? y - 1 : -1, z ? z : 1000, hid);
    }
    fclose(f); rename(tmp, p);
}
void dm_haptics_android_tap(void); void dm_haptics_android_tap_soft(void); void dm_haptics_android_device(int id); void dm_haptics_android_set(int on);   // the backends' starts are in front_input.h (the shell calls them)
void dm_haptics_suspend(unsigned reason, int suspended);
__attribute__((weak)) void dm_overlay_redraw(void) {}   // the backend presents the last frame again (the pause menu changed while the game is held)

// ---- holding the game: in the background and while the pause menu is open. Its clock reads wait (reason 1) and its audio goes to the silent sink ----
static _Atomic int g_running, g_bg, g_menu;
__attribute__((weak)) int vk_lsfg_available(void) { return 0; }   // the null renderer has no LSFG
int dm_framegen_enabled(void) {
    return atomic_load(&g_set_framegen) && vk_lsfg_available();
}
int dm_framegen_target(void) { return atomic_load(&g_set_fg_target); }
int dm_game_held(void) { return atomic_load(&g_bg) || atomic_load(&g_menu); }
static pthread_mutex_t g_hold_mu = PTHREAD_MUTEX_INITIALIZER; static int g_held;
static _Atomic int g_ime_on;
static _Atomic int g_tx_on;   // text entry open (front_text_input): the game is held as by the menu
static _Atomic int g_pulse; static _Atomic uint64_t g_pulse_end; static int g_clk_held;   // (c3riga1) solo_pulse: the clock alone goes on for a moment under the open menu, its sound still off
static void hold_sync(void) {
    pthread_mutex_lock(&g_hold_mu);
    int other = atomic_load(&g_bg) || atomic_load(&g_tx_on) || atomic_load(&g_ime_on), want = other || atomic_load(&g_menu), clk = other || (atomic_load(&g_menu) && !atomic_load(&g_pulse));
    if (want && !g_held) { dm_movie_hold(1); dm_audio_suspend(1); }
    if (clk != g_clk_held) { g_clk_held = clk; guest_clock_freeze_for(1, clk); }
    if (!want && g_held) { dm_audio_suspend(0); dm_movie_hold(0); }
    g_held = want;
    pthread_mutex_unlock(&g_hold_mu);
}
static void shake_sensor(int on);   // the accelerometer, off in the background (input, below)
static void motion_set(int on);     // the pause menu's Motion aiming row: the gyroscope on or off, live (input, below)
static void go_background(void) { if (!atomic_load(&g_running) || atomic_exchange(&g_bg, 1)) return; dm_focus_set(2); dm_focus_set(3);   // through OutOfFocus, as a game sees HOME and then the suspension (front_mac.m does the same)
    hold_sync(); dm_gfx_suspend(1); shake_sensor(0); }
static void go_foreground(void) { if (!atomic_load(&g_running) || !atomic_exchange(&g_bg, 0)) return; dm_gfx_suspend(0); hold_sync(); dm_focus_set(2); shake_sensor(1); }
void dm_perf_gpu_release(void);   // perf_android.c: the GPU's clock control back to its governor (DM_GPU_TURBO)
// The clock control goes back after go_background: its dm_gfx_suspend waits for the presents in progress, and one of them could otherwise set the GPU's power control again
static void on_pause(ANativeActivity *a) { (void)a; go_background(); dm_perf_gpu_release(); }
// Back in front, the game is out of focus until the window has the input focus again (Android sends it after onResume): without this it stayed OutOfFocus for good,
// and Blasphemous 2's Unity, which asks for focus notifications, kept its title paused and ignored every press after a trip to another app. A window losing focus while in
// front (a system dialog, the notification shade) is OutOfFocus as on the Switch's HOME overlay
// The system bars off the screen: AWINDOW_FLAG_FULLSCREEN hides the status bar only, so on a device with three-button or gesture navigation the bar (Back, Home, Recents)
// sat over the bottom of the picture and the touch controls. Immersive-sticky full screen hides both: an edge swipe shows them until they slide away again. Asked again each
// time the window gets the focus back (a dialog, the notification shade or another app brings the bars back) and at each resume. Through JNI on the main thread (the
// app has no Java of its own): getWindow().getDecorView().setSystemUiVisibility(IMMERSIVE_STICKY | FULLSCREEN | HIDE_NAVIGATION | LAYOUT_STABLE | LAYOUT_FULLSCREEN |
// LAYOUT_HIDE_NAVIGATION), deprecated since Android 11 but still honoured. DM_IMMERSIVE=0 (env.txt) leaves the bars as before. The idea is droidplay-core b4557945f's
static void immersive(ANativeActivity *a) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_IMMERSIVE"); on = !(e && *e == '0'); }
    if (!on || !a || !a->env || !a->clazz) return;
    JNIEnv *E = a->env; jobject w = NULL, d = NULL; int ok = 0;
    jclass ca = (*E)->GetObjectClass(E, a->clazz); jmethodID gw = ca ? (*E)->GetMethodID(E, ca, "getWindow", "()Landroid/view/Window;") : NULL;
    if (gw && !(*E)->ExceptionCheck(E)) w = (*E)->CallObjectMethod(E, a->clazz, gw);
    if (w && !(*E)->ExceptionCheck(E)) { jclass cw = (*E)->GetObjectClass(E, w); jmethodID gd = cw ? (*E)->GetMethodID(E, cw, "getDecorView", "()Landroid/view/View;") : NULL;
        if (gd && !(*E)->ExceptionCheck(E)) d = (*E)->CallObjectMethod(E, w, gd); }
    if (d && !(*E)->ExceptionCheck(E)) { jclass cv = (*E)->GetObjectClass(E, d); jmethodID sv = cv ? (*E)->GetMethodID(E, cv, "setSystemUiVisibility", "(I)V") : NULL;
        if (sv && !(*E)->ExceptionCheck(E)) { (*E)->CallVoidMethod(E, d, sv, (jint)(0x1000 | 0x4 | 0x2 | 0x100 | 0x400 | 0x200)); ok = !(*E)->ExceptionCheck(E); } }
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    static int said; if (!said++) { if (ok) LOG("[front] system bars hidden, immersive-sticky (DM_IMMERSIVE=0 leaves them)"); else LOG("[RED] [front] the system bars could not be hidden (setSystemUiVisibility failed)"); }
}
static void on_window_focus(ANativeActivity *a, int focused) { if (focused) immersive(a); if (atomic_load(&g_running) && !atomic_load(&g_bg)) dm_focus_set(focused ? 1 : 2); }
// A save manager's request, or a RomFS the app cannot read (romfs_readable), asked the app to end (ANativeActivity_onCreate): Activity.finish() when it is resumed, through JNI on the main thread.
// ANativeActivity_finish, from onCreate or from here, left the activity on the screen (Y700, Android 16), and porter's am start -W waited out its timeout
static _Atomic int g_quit;   // the menu's Exit and the boot's quit requests write it from their threads; on_resume reads it on the main one
static void act_finish(ANativeActivity *a) {
    JNIEnv *E = a->env; jclass c = (*E)->GetObjectClass(E, a->clazz); jmethodID m = c ? (*E)->GetMethodID(E, c, "finish", "()V") : NULL;
    if (m) (*E)->CallVoidMethod(E, a->clazz, m);
    if (!m || (*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] Activity.finish() failed: the app ends itself"); _exit(0); }
}
// #294: Game Mode can change while the app is paused. Query on every resume, including NativeActivity without Java helpers.
extern void dm_perf_game_mode(int mode);
static void activity_game_mode(ANativeActivity *a) {
    int mode = 0; JNIEnv *E = a->env;
    if (a->sdkVersion >= 31) {
        if ((*E)->PushLocalFrame(E, 8) < 0) (*E)->ExceptionClear(E);
        else {
            do {
                jclass c = (*E)->GetObjectClass(E, a->clazz); if ((*E)->ExceptionCheck(E) || !c) break;
                jmethodID service = (*E)->GetMethodID(E, c, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"); if ((*E)->ExceptionCheck(E) || !service) break;
                jstring name = (*E)->NewStringUTF(E, "game"); if ((*E)->ExceptionCheck(E) || !name) break;
                jobject manager = (*E)->CallObjectMethod(E, a->clazz, service, name); if ((*E)->ExceptionCheck(E) || !manager) break;
                c = (*E)->GetObjectClass(E, manager); if ((*E)->ExceptionCheck(E) || !c) break;
                jmethodID get = (*E)->GetMethodID(E, c, "getGameMode", "()I"); if ((*E)->ExceptionCheck(E) || !get) break;
                int value = (*E)->CallIntMethod(E, manager, get); if ((*E)->ExceptionCheck(E)) break;
                mode = value;
            } while (0);
            if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
            (*E)->PopLocalFrame(E, NULL);
        }
    }
    dm_perf_game_mode(mode);   // absent service / older Android keeps the standard policy
}
static void on_resume(ANativeActivity *a) { if (g_quit) { act_finish(a); return; } immersive(a); activity_game_mode(a); go_foreground(); }
static void on_destroy(ANativeActivity *a) { (void)a; dm_perf_gpu_release(); _exit(0); }   // one game per process

// ---- input ----
static AInputQueue *g_queue; static _Atomic(ALooper *) g_ilooper;
// Java's dialog has its own input channel; hand its events to the normal input thread.
typedef struct ext_touch { const AInputEvent *event; struct ext_touch *next; unsigned epoch; } ext_touch;
static pthread_mutex_t g_ext_touch_mu = PTHREAD_MUTEX_INITIALIZER;
static ext_touch *g_ext_touch_head, *g_ext_touch_tail;
static _Atomic int g_ext_touch_enabled;
typedef const AInputEvent *(*motion_from_java_fn)(JNIEnv *, jobject);
typedef const AInputEvent *(*key_from_java_fn)(JNIEnv *, jobject);
typedef void (*input_release_fn)(const AInputEvent *);
static motion_from_java_fn g_motion_from_java;
static key_from_java_fn g_key_from_java;
static input_release_fn g_input_release;
static pthread_once_t g_ext_touch_once = PTHREAD_ONCE_INIT;
static void ext_touch_init(void) {
    g_motion_from_java = (motion_from_java_fn)dlsym(RTLD_DEFAULT, "AMotionEvent_fromJava");
    g_key_from_java = (key_from_java_fn)dlsym(RTLD_DEFAULT, "AKeyEvent_fromJava");
    g_input_release = (input_release_fn)dlsym(RTLD_DEFAULT, "AInputEvent_release");
}
static jboolean external_event(JNIEnv *env, jobject java_event, int key, int touch) {
    pthread_once(&g_ext_touch_once, ext_touch_init);
    if (!java_event || !dm_external_active() || !g_input_release || (key ? !g_key_from_java : !g_motion_from_java)) return JNI_FALSE;
    unsigned epoch = atomic_load(&g_external_epoch);
    const AInputEvent *event = key ? g_key_from_java(env, java_event) : g_motion_from_java(env, java_event);
    ext_touch *item = event ? malloc(sizeof *item) : NULL;
    if (!item) { if (event) g_input_release(event); return JNI_FALSE; }
    *item = (ext_touch){event, NULL, epoch};
    pthread_mutex_lock(&g_ext_touch_mu);
    if (g_ext_touch_tail && g_ext_touch_tail->epoch == item->epoch && external_moves_match(g_ext_touch_tail->event, event)) {
        g_input_release(g_ext_touch_tail->event); g_ext_touch_tail->event = event; free(item);
    } else {
        if (g_ext_touch_tail) g_ext_touch_tail->next = item; else g_ext_touch_head = item;
        g_ext_touch_tail = item;
    }
    if (touch) atomic_store(&g_ext_touch_enabled, 1);
    pthread_mutex_unlock(&g_ext_touch_mu);
    if (g_ilooper) ALooper_wake(g_ilooper);
    return JNI_TRUE;
}
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalTouch(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 0, 1); }
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalControllerKey(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 1, 0); }
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalControllerMotion(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 0, 0); }
void dm_audio_route_device(int32_t id);
int32_t dm_aaudio_get_device(void);
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalAudio(JNIEnv *env, jclass cls, jint id) { (void)env; (void)cls; dm_audio_route_device(id); }
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalAudioSelected(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_aaudio_get_device(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalHaptic(JNIEnv *env, jclass cls) { (void)env; (void)cls; dm_haptics_android_tap(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalInput(JNIEnv *env, jclass cls, jlong buttons, jint lx, jint ly, jint rx, jint ry, jboolean menu) {
    (void)env; (void)cls;
    uint64_t old = atomic_exchange(&g_ext_buttons, (uint64_t)buttons);
    atomic_fetch_or(&g_ext_presses, (uint64_t)buttons & ~old);
    if (((uint64_t)buttons & ~old) || menu) dm_haptics_android_tap();
    atomic_store(&g_ext_lx, lx); atomic_store(&g_ext_ly, ly); atomic_store(&g_ext_rx, rx); atomic_store(&g_ext_ry, ry);
    if (menu) atomic_fetch_add(&g_ext_menu, 1);
    if (g_ilooper) ALooper_wake(g_ilooper);
}
// Each controller is a player of its own, as on the Mac (front_mac.m): it takes a slot (pad_slots.h) the first time it sends input that counts (a mapped key, or
// an axis past its dead zone or threshold: a device that says it is a gamepad and sends nothing or only idle reports takes none, issues #22 and #210), player 1
// first. Only a controller as pad_watch counts one takes a slot (not virtual, a gamepad or a joystick); every other device's input (a keyboard's or a remote's keys,
// `adb shell input`) is player 1's, as before. A controller that comes back gets its player back by its InputDevice descriptor (read at its first input, pad_key_now,
// as a DualSense sends input before pad_watch sees it), also when it comes back under a new id before pad_watch's next poll freed the old one, and pad_watch frees
// the slot when the device goes. The touch gamepad, shaking and the game's rumble stay player 1's. DM_PAD_MERGE=1: every controller is player 1, as before
static uint64_t g_btn[DM_PLAYERS]; static float g_ax[DM_PLAYERS][8]; static int g_pad_used;   // per player: lx ly rx ry lt rt hatx haty
static pad_slots g_slots; static int g_pad_merge = -1;
static struct { int id; char key[64]; } g_dev_key[16]; static int g_ndev_key;   // each controller's descriptor (its name when it has none), from pad_watch
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // the slots, the keys and the per-player state: the input thread and pad_watch
static int jx(JNIEnv *E) { if (!(*E)->ExceptionCheck(E)) return 0; (*E)->ExceptionClear(E); return 1; }
static JavaVM *g_vm; static jclass g_in_cls; static jmethodID g_in_get, g_in_desc, g_in_name, g_in_src, g_in_virt;   // InputDevice for the input thread (input_thread attaches it)
static void pad_key_now(int id, char *out, size_t n) {   // input thread: a controller's descriptor (its name when it has none) before pad_watch learns it; "" when unknown
    JNIEnv *E = NULL; out[0] = 0;
    if (!g_vm || !g_in_cls || (*g_vm)->GetEnv(g_vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) return;
    jobject d = (*E)->CallStaticObjectMethod(E, g_in_cls, g_in_get, id); if (jx(E) || !d) return;
    jmethodID m[2] = { g_in_desc, g_in_name };
    for (int k = 0; k < 2 && !out[0]; k++) {
        jstring s = m[k] ? (*E)->CallObjectMethod(E, d, m[k]) : NULL; const char *c = !jx(E) && s ? (*E)->GetStringUTFChars(E, s, NULL) : NULL;
        if (c) { snprintf(out, n, "%s", c); (*E)->ReleaseStringUTFChars(E, s, c); }
        if (s) (*E)->DeleteLocalRef(E, s);
    }
    (*E)->DeleteLocalRef(E, d);
}
// input thread: a device by pad_watch's test. 1: a controller (not virtual, a gamepad or a joystick); 0: not one; -1: gone (InputDevice.getDevice gives null);
// -2: unknown (Java cannot be asked on this thread)
static int pad_dev_kind(int id) {
    JNIEnv *E = NULL;
    if (!g_vm || !g_in_cls || !g_in_src || !g_in_virt || (*g_vm)->GetEnv(g_vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) return -2;
    jobject d = (*E)->CallStaticObjectMethod(E, g_in_cls, g_in_get, id); if (jx(E)) return -2; if (!d) return -1;
    jint src = (*E)->CallIntMethod(E, d, g_in_src); jboolean virt = (*E)->CallBooleanMethod(E, d, g_in_virt); int bad = jx(E);
    (*E)->DeleteLocalRef(E, d);
    return bad ? -2 : !virt && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK);
}
// A physical controller's face buttons by their label (an Xbox controller's A is the game's A) instead of by their position: the game's own prompts name the button
// (A to confirm, B to go back), which an Xbox controller's labels match and its positions do not. Label or position is a property of the player's controller, not of
// the game, so it is the pause menu's Face buttons row (settings.txt labels=, kept per device), or until the player chooses there DM_PAD_LABEL=1 in env.txt
// (DM_PAD_XBOX=1, its first name, still counts). Only a controller is remapped: the on-screen gamepad sends the game's buttons as they are (the Switch layout,
// with A, B, X and Y on the buttons, as the prompts name them). The row changes it at once: the menu's own A and B follow it
static int pad_labels(void) {
    int s = atomic_load(&g_set_labels); if (s >= 0) return s;
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_PAD_LABEL"); if (!e) e = getenv("DM_PAD_XBOX"); on = e && atoi(e) ? 1 : 0; }
    return on;
}
static uint64_t key_bit(int32_t k) {   // Nintendo layout by position: the bottom face button is B, the right one A (as the iOS front end maps)
    if (pad_labels()) switch (k) {   // by label instead: A is A, B is B, X is X, Y is Y (the pause menu and the text entry follow it: A confirms, B erases)
    case AKEYCODE_BUTTON_A: return DM_BTN_A; case AKEYCODE_BUTTON_B: return DM_BTN_B; case AKEYCODE_BUTTON_X: return DM_BTN_X; case AKEYCODE_BUTTON_Y: return DM_BTN_Y;
    default: break;
    }
    switch (k) {
    case AKEYCODE_BUTTON_A: return DM_BTN_B; case AKEYCODE_BUTTON_B: return DM_BTN_A; case AKEYCODE_BUTTON_X: return DM_BTN_Y; case AKEYCODE_BUTTON_Y: return DM_BTN_X;
    case AKEYCODE_BUTTON_L1: return DM_BTN_L; case AKEYCODE_BUTTON_R1: return DM_BTN_R; case AKEYCODE_BUTTON_L2: return DM_BTN_ZL; case AKEYCODE_BUTTON_R2: return DM_BTN_ZR;
    case AKEYCODE_BUTTON_THUMBL: return DM_BTN_LS; case AKEYCODE_BUTTON_THUMBR: return DM_BTN_RS; case AKEYCODE_BUTTON_START: return DM_BTN_PLUS; case AKEYCODE_BUTTON_SELECT: return DM_BTN_MINUS;
    case AKEYCODE_DPAD_UP: return DM_BTN_UP; case AKEYCODE_DPAD_DOWN: return DM_BTN_DOWN; case AKEYCODE_DPAD_LEFT: return DM_BTN_LEFT; case AKEYCODE_DPAD_RIGHT: return DM_BTN_RIGHT;
    default: return 0;
    }
}
static int32_t axis(float v) { return dm_stick_axis(v); }
static uint64_t g_shake_btn;   // DM_BTN_SHAKE while the device is being shaken (below); input thread only
static uint64_t pad_axis_buttons(const float axes[8]) {
    uint64_t b = 0;
    if (axes[4] > 0.5f) b |= DM_BTN_ZL;
    if (axes[5] > 0.5f) b |= DM_BTN_ZR;
    if (axes[6] < -0.5f) b |= DM_BTN_LEFT;
    if (axes[6] > 0.5f) b |= DM_BTN_RIGHT;
    if (axes[7] < -0.5f) b |= DM_BTN_UP;
    if (axes[7] > 0.5f) b |= DM_BTN_DOWN;
    return b;
}
static _Atomic int g_pad_aim;   // player 1's controller holds ZL (motion_feed: the gyroscope's own speed while aiming)
static void pad_publish(int p) {   // caller holds g_slot_mu
    uint64_t b = g_btn[p] | (p ? 0 : g_shake_btn) | pad_axis_buttons(g_ax[p]); if (!p) atomic_store(&g_pad_aim, (b & DM_BTN_ZL) != 0);
    int32_t lx, ly, rx, ry; dm_stick_xy(g_ax[p][0], g_ax[p][1], &lx, &ly); dm_stick_xy(g_ax[p][2], g_ax[p][3], &rx, &ry);
    dm_pad_set_player(p, b, lx, -ly, rx, -ry);   // Android's y grows downward, the Switch's upward
}
static const void *pad_owner(int id) { return (const void *)((uintptr_t)(uint32_t)id + 1); }   // the slot table's key for a device id (never null)
// Devices that sent input and hold no slot, so the input thread asks Java about each once: st 0, not a controller as pad_watch counts one (a keyboard's or a
// remote's keys, `adb shell input`'s virtual device): its input is player 1's, as all input was before, and it takes no slot; 1, a controller that has sent
// only idle reports so far (issue #210's silent system device: it never takes a player); 2, a controller refused because every player is taken (logged once,
// and asked about again only when a player is free, pad_gone). Caller holds g_slot_mu
static struct { int id, st; } g_noslot[16]; static int g_nnoslot;
// The player of a device's input: its slot, taken the first time it sends input that counts (take: a mapped key going down, or an axis past its dead zone or threshold, the
// test pad_mark_used is called on); 0 for a device that is not a controller; -1 for a controller with no player. Caller holds g_slot_mu
static int pad_player(int id, int32_t src, int take) {
    if (g_pad_merge < 0) { const char *e = getenv("DM_PAD_MERGE"); g_pad_merge = e && atoi(e) != 0; }
    if (g_pad_merge) return 0;
    int p = pad_slot_of(&g_slots, pad_owner(id)); if (p >= 0) return p;
    int i = 0; while (i < g_nnoslot && g_noslot[i].id != id) i++;
    if (i == g_nnoslot) {   // its first input: pad_watch's test (not virtual, a gamepad or a joystick); the event's source stands in when Java cannot be asked
        int k = pad_dev_kind(id);
        if (k == -2) k = id >= 0 && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK);
        if (i == 16) { memmove(g_noslot, g_noslot + 1, 15 * sizeof *g_noslot); i = 15; } else g_nnoslot++;
        g_noslot[i].id = id; g_noslot[i].st = k == 1;   // (gone already: pad_watch would not count it either)
        if (k != 1) LOG("[input] device %d is not a controller: its input is player 1's, and it takes no player", id);
    }
    if (!g_noslot[i].st) return 0;
    if (g_noslot[i].st == 2 || !take) return -1;
    const char *key = ""; for (int j = 0; j < g_ndev_key; j++) if (g_dev_key[j].id == id) key = g_dev_key[j].key;
    char now[64]; if (!*key) { pad_key_now(id, now, sizeof now); key = now; }
    int q = pad_slot_named(&g_slots, key);   // a fast reconnect: the same controller back under a new id before pad_watch's next poll freed the old one
    if (q >= 0) { int old = (int)((uintptr_t)g_slots.owner[q] - 1);
        if (pad_dev_kind(old) == -1) { pad_slot_free(&g_slots, g_slots.owner[q]); LOG("[input] controller (device %d) is back as device %d", old, id); } }
    p = pad_slot_take(&g_slots, pad_owner(id), key);
    if (p < 0) { g_noslot[i].st = 2; LOG("[input] controller (device %d): all %d players are taken, it is not used until one is free", id, DM_PLAYERS); return -1; }
    g_noslot[i] = g_noslot[--g_nnoslot];   // (it holds a slot now)
    g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]);
    LOG("[input] controller (device %d) is player %d (npad %#x)", id, p + 1, dm_player_npad(p));
    return p;
}
static void pad_learn(int id, const char *key) {   // pad_watch: a controller's descriptor, kept for when it takes a slot (and on the slot it holds already)
    pthread_mutex_lock(&g_slot_mu);
    int i = 0; while (i < g_ndev_key && g_dev_key[i].id != id) i++;
    if (i == 16) { memmove(g_dev_key, g_dev_key + 1, 15 * sizeof *g_dev_key); i = 15; } else if (i == g_ndev_key) g_ndev_key++;
    g_dev_key[i].id = id; snprintf(g_dev_key[i].key, sizeof g_dev_key[i].key, "%s", key);
    int p = pad_slot_of(&g_slots, pad_owner(id)); if (p >= 0) snprintf(g_slots.last[p], sizeof g_slots.last[p], "%s", key);
    pthread_mutex_unlock(&g_slot_mu);
}
static void pad_gone(int id) {   // pad_watch: the device went; its player is free, with nothing left pressed, and a controller refused for want of a player may take it
    pthread_mutex_lock(&g_slot_mu);
    int p = pad_slot_free(&g_slots, pad_owner(id));
    for (int i = 0; i < g_nnoslot; ) if (g_noslot[i].id == id) g_noslot[i] = g_noslot[--g_nnoslot]; else { if (p >= 0 && g_noslot[i].st == 2) g_noslot[i].st = 1; i++; }
    if (p >= 0) { g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]); pad_publish(p); dm_pad_players(pad_slot_mask(&g_slots) | 1); LOG("[input] player %d is free", p + 1); }
    // player 1's controller went: its rumble back to the phone until the next player 1 sends input (pad_mark_used); pad_watch hands it back only when no controller is
    // in use, so with player 2's still in use the game's rumble went to a device that was gone. (Under the lock: a controller taking player 1 next routes it after this)
    if (p == 0) dm_haptics_android_device(-1);
    pthread_mutex_unlock(&g_slot_mu);
}
// ---- the on-screen gamepad (overlay_layout.h): a pointer that goes down on a control keeps it until it lifts; every other pointer is the game's touch screen ----
static _Atomic int g_overlay = 1;   // shown until a controller sends input, restored at the next touch if enabled
int dm_c3_touch(void) { return atomic_load(&g_overlay) != 0; }
static _Atomic int g_pads;          // controllers attached and used (pad_watch), for the vibration handoff
static _Atomic int g_pad_in = -1;   // the device that last sent a controller's input (handle_event), which pad_watch then counts
static _Atomic int g_knob[2][2];    // the sticks' knob offsets, in 1/10000 of the stick radius
static _Atomic int64_t g_press_t[16], g_menu_t, g_stick_t[2];   // when each overlay button (by DM_BTN_* bit), the menu button and each stick went down, 0 = not held
static _Atomic uint64_t g_touch_btn;   // the overlay buttons held, cleared by the menu or keyboard
uint32_t dm_c3_touch_btn(void) { return (uint32_t)atomic_load(&g_touch_btn); }   // (patch-c3hint3: i tasti tenuti premuti non lampeggiano)
static int64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
// A system input device can report itself as an active controller (issues #22, #210). The saved choice must still work, and the menu must stay reachable.
int dm_overlay_visible(void) { return atomic_load(&g_set_overlay) && atomic_load(&g_overlay) && dm_c3_ctl_mode() != 1 ? 1 : 2; }   // (c3menu1: the controller row on Yes hides the touch gamepad)
int dm_overlay_layout(void) {   // the phone's layout in a window at least OV_PHONE_ASPECT wide for its height (overlay_layout.h)
    static int last_w = -1, last_h = -1, last_x = -1, phone;
    ANativeWindow *w = phone_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, wh = w ? ANativeWindow_getHeight(w) : 0, ext = dm_external_active();
    if (ww != last_w || wh != last_h || ext != last_x) { last_w = ww; last_h = wh; last_x = ext; phone = ov_layout_for_size(ww, wh);   // (an external display takes the band away: ov_band)
        { const char *t = getenv("DM_OVERLAY_TABLET"); if (!(t && atoi(t))) phone = 1; }   // nx2arm-c3: always the phone's layout (ours), also in a small or split-screen window; DM_OVERLAY_TABLET=1 brings the tablet's back
        if (wh > 0) { LOG("[overlay] window %dx%d: the %s layout", ww, wh, phone ? "phone" : "tablet"); } }
    return phone;
}
static void c3_wm_set(int on); static _Atomic int g_c3_wm, g_c3_wm_seen; static _Atomic int64_t g_c3_mac_t[3];   // (c3act3: seen = the weapon menu opened since − was taken)   // (patch-c3act1, below)
static int c3_cur_set(void) {   // (patch-c3ctx3) the context set in use: followed in play, kept while the menu or the editor is open
    if (atomic_load(&g_edit) || atomic_load(&g_menu)) return atomic_load(&g_cset);
    int dm_c3_ctx_set(void); int s = dm_c3_ctx_set(); if (s < 0 || s >= CSETS) s = 0;
    if (atomic_load(&g_c3_wm)) {   // (patch-c3act1) MENU ARMA holding −: let go once the weapon menu closed, or if it did not open within 3 s
        int64_t t0 = atomic_load(&g_c3_mac_t[2]);
        if (s == 2) atomic_store(&g_c3_wm_seen, 1); else if (atomic_load(&g_c3_wm_seen) || mono_ns() - t0 > 3000000000LL) c3_wm_set(0);
    }
    if (atomic_exchange(&g_cset, s) != s) { atomic_fetch_add(&g_cust_ver, 1); static int n; if (n++ < 300) LOG("[c3ctx] layout set -> %s", s ? CSET_NAMES[s] : "game"); }
    return s;
}
// patch-c3hub2 (NxBridge, Crysis 3): the gear stays in one place, in every pad, and cannot be dragged: DM_C3_HUB_XY=<x>,<y> (fractions of the window; default
// (patch-c3hub3) 0.5,0.0485: at the top in the middle, the layout's own place; hub2 had it low on the left, 0.0625,0.866)
static int c3_hub_fixed(float *x, float *y) {
    static float fx = -1, fy = -1;
    if (fx < 0) { const char *e = getenv("DM_C3_HUB_XY"); float a = 0.5f, b = 0.0485f; if (e) sscanf(e, "%f,%f", &a, &b); fx = fminf(fmaxf(a, 0), 1); fy = fminf(fmaxf(b, 0), 1); }
    if (!ov_c3_hub_on()) return 0; *x = fx; *y = fy; return 1;
}
static int c3_maprect70(float r[4]) {   // the minimap's rectangle at 70 % and the high place (DM_C3_MAP_TAP=x0,y0,x1,y1; DM_C3_MAP_TAP=0 off; needs DM_C3_HUDSHIFT)
    static int on = -1; static float q[4] = {0.030f, 0.0f, 0.145f, 0.185f};
    if (on < 0) { const char *e = getenv("DM_C3_MAP_TAP"); on = getenv("DM_C3_HUDSHIFT") != NULL && !(e && !strcmp(e, "0")); if (e && on) sscanf(e, "%f,%f,%f,%f", &q[0], &q[1], &q[2], &q[3]); }
    memcpy(r, q, sizeof q); return on;
}
int dm_c3_hud_anchor(float *fx, float *fy) { float r[4]; (void)c3_maprect70(r); *fx = r[0]; *fy = r[1]; return 1; }   // (c3hud2) the minimap's top left corner at 70 % (fractions of the screen): the draw keeps it there whatever the size
#define C3_HUD_STEP (90.0f / 1080.0f)   // the HUD tab's place: one step down is 90 pixels of a 1080 pass (gfx_vk_exec_draws.inc draws the same)
int dm_c3_hud3d(void) __attribute__((weak)), dm_c3_map_box(float b[4]) __attribute__((weak)), dm_c3_pic_aspect(void) __attribute__((weak));   // loader.c (c3mappa1), gfx_vk_present.c
__attribute__((weak)) void dm_picture_rect(float r[4]);   // gfx_vk_present.c
static float c3_pic(float p[4]) {   // where the game's picture is in the window (x, y, width, height in parts of it: all of it at 20:9, with borders at 16:9 and 16:10); returns its shape
    p[0] = p[1] = 0; p[2] = p[3] = 1; if (dm_picture_rect) dm_picture_rect(p); if (p[2] <= 0 || p[3] <= 0) { p[0] = p[1] = 0; p[2] = p[3] = 1; }
    int a = dm_c3_pic_aspect ? dm_c3_pic_aspect() : 0; return a >= 10000 && a <= 40000 ? (float)a / 10000.0f : 20.0f / 9.0f;
}
static int c3_maptap(float m[4]) {   // the high minimap's rectangle (parts of the window), 0 with the minimap where the game puts it: a touch there is the visor key, which sits small on its lower right corner.
    // (c3mappa1) loader.c puts the minimap there and says where it is, for every Safe Area and picture shape; the old way (dm_c3_hud3d 0): its rectangle at 70 %, grown with the size
    if (dm_c3_hudpos() == 1) return 0;
    if (dm_c3_hud3d && dm_c3_hud3d()) {
        float p[4], b[4], a = c3_pic(p); if (!dm_c3_map_box || !dm_c3_map_box(b)) c3h_map_default(a, (float)dm_c3_hudsz(), b);
        m[0] = p[0] + b[0] * p[2]; m[1] = p[1] + b[1] * p[3]; m[2] = p[0] + b[2] * p[2]; m[3] = p[1] + b[3] * p[3]; return 1;
    }
    float r[4]; if (!c3_maprect70(r)) return 0;
    float k = (float)dm_c3_hudsz() / 70.0f; m[0] = r[0]; m[1] = r[1]; m[2] = r[0] + (r[2] - r[0]) * k; m[3] = m[1] + (r[3] - r[1]) * k; return 1;
}
int dm_c3_high_map(float m[4]);
int dm_c3_high_map(float m[4]) { return dm_is_c3() && c3_maptap(m); }   // gfx_vk_present.c: the counter in the same corner goes beside it
static void c3_mapkey_at(const float m[4], float sc, float *x, float *y, float *s) {   // the visor key on the high minimap: small, over its lower right corner (sc: DM_C3_MAP_KEY)
    if (dm_c3_hud3d && dm_c3_hud3d()) { float p[4], a = c3_pic(p), k = (float)dm_c3_hudsz() / 80.0f; *x = m[2] - 26 * k / 1080 * p[2] / a; *y = m[3] - 30 * k / 1080 * p[3]; *s = sc * 0.857f * k * p[3]; return; }
    float k = (float)dm_c3_hudsz() / 70.0f; *x = m[2] - 0.0237f * k; *y = m[3] - 0.035f * k; *s = sc * k * 0.75f;
}
static int c3_visor_on_map(void) { float m[4]; return c3_maptap(m); }   // the visor key sits on the minimap
static int c3_mapkey_is(const ov_ctl *c) { return c->kind == OV_BUTTON && c->btn == DM_BTN_UP; }   // the control that is the map key: the visor (the d-pad's Up button)
int dm_c3_car_pad(void) { return atomic_load(&g_cset) == 4; }   // (c3auto)
// (c3auto) the vehicle pad's own places (centre, in parts of the window; size), until the player moves them: nothing of it comes from the game's pad but the left stick.
// The right thumb has go, brake and handbrake together; getting out is far from them
static int c3_car_place(int layout, int ctl, float *x, float *y, float *s) {
    static const float P[8][3] = {{0.900f, 0.690f, 1.55f}, {0.785f, 0.800f, 1.25f}, {0.795f, 0.565f, 1.00f}, {0.940f, 0.150f, 1.00f}, {0.865f, 0.150f, 0.85f}, {0.905f, 0.420f, 1.00f}, {0.700f, 0.700f, 0.95f}, {0.705f, 0.875f, 0.85f}};
    int k = ov_c3_car(&OV_LAYOUTS[layout][ctl]); if (k < 0) return 0;
    *x = P[k][0]; *y = P[k][1]; *s = P[k][2]; return 1;
}
static int custom_place(int layout, int ctl, float *x, float *y, float *s) {   // a control's own place and size as saved (the editor's own while it is open)
    if (layout < 0 || layout > 1 || ctl < 0 || ctl >= OV_N) return 0;
    float hx, hy; int hub = OV_LAYOUTS[layout][ctl].kind == OV_MENU && c3_hub_fixed(&hx, &hy);   // (patch-c3hub2; nx2arm-c3: the editor can move it: its place, else the fixed one)
    int set = hub ? 0 : c3_cur_set();   // (patch-c3ctx3; the gear: one place for every pad, the game's)
    { float m[4]; if (!set && !atomic_load(&g_edit) && c3_mapkey_is(&OV_LAYOUTS[layout][ctl]) && c3_maptap(m)) {   // the visor key, small, on the high minimap's corner; a touch anywhere on the minimap is the key
        static float sc = -1; if (sc < 0) { const char *e = getenv("DM_C3_MAP_KEY"); sc = e ? (float)atof(e) : 0.55f; }
        if (sc > 0) { c3_mapkey_at(m, sc, x, y, s);
            int dm_c3_visor_open(void) __attribute__((weak)); if (dm_c3_visor_open && dm_c3_visor_open()) { int z0 = atomic_load(&g_custs[0][0][layout][ctl][2]); float big = z0 ? z0 / 1000.0f : 1; if (big > *s) *s = big; }   // the user: binoculars open, the key that closes them is as big as on the pad
            return 1; } } }
    _Atomic int *c = g_custs[set][atomic_load(&g_edit) ? 1 : 0][layout][ctl]; int cx = atomic_load(&c[0]), cy = atomic_load(&c[1]), z = atomic_load(&c[2]);
    float px, py, ps; if (set == 4 && c3_car_place(layout, ctl, &px, &py, &ps)) { *s = z ? z / 1000.0f : ps; *x = cx && cy ? (cx - 1) / 10000.0f : px; *y = cx && cy ? (cy - 1) / 10000.0f : py; return 1; }   // (c3auto)
    if (set) { _Atomic int *g = g_custs[0][0][layout][ctl]; if (!cx || !cy) { cx = atomic_load(&g[0]); cy = atomic_load(&g[1]); } if (!z) z = atomic_load(&g[2]); }   // (the game's place)
    *s = z ? z / 1000.0f : 1;
    if (!cx || !cy) { if (hub) { *x = hx; *y = hy; return 1; } return 0; }
    *x = (cx - 1) / 10000.0f; *y = (cy - 1) / 10000.0f; return 1;
}
int dm_overlay_off(int layout, int ctl); static int c3_hit_shape(const ov_ctl *c, const float b[4], float H, float o[4]);
static void c3_drawn(const ov_ctl *c, float s, float *w, float *h) {   // half of a key's picture, in window heights (the shoulder keys' boxes are much wider than what is drawn)
    float k = dm_overlay_scale() * s / 2, b[4] = {0, 0, c->w * k, c->h * k}, o[4]; if (c3_hit_shape(c, b, 1, o)) { *w = o[0]; *h = o[1]; } else *w = *h = fminf(b[2], b[3]);
}
// (c3mappa1) the high minimap is itself a key (the visor), so a key that would lie on it goes beside it, and the ones after it make room: the armour's (it shows with the automatic armour off, and in
// the tutorial, which asks for it), and at 16:9 and 16:10, where the picture has borders and the minimap is further in, night vision's. Only in play: the saved places, which the editor shows, stay
static void c3_beside_map(int layout, int ctl, float *x, float *y, float s) {
    const ov_ctl *L = OV_LAYOUTS[layout]; float m[4], p[4];
    if (!dm_is_c3() || L[ctl].kind != OV_BUTTON || c3_mapkey_is(&L[ctl]) || atomic_load(&g_edit) || atomic_load(&g_cset) || !c3_maptap(m)) return;
    float wide = c3_pic(p), gap, hw, hh; wide *= p[3] / p[2]; gap = 0.009f / wide; c3_drawn(&L[ctl], s, &hw, &hh);   // (wide: the window's own shape)
    if (*y + hh <= m[1] - 0.15f || *y - hh >= m[3] + 0.15f) return;   // far above or under it
    struct { int i, moved; float x, y, w, h; } k[OV_N]; int n = 0;
    for (int i = 0; i < OV_N; i++) {   // the pad's keys, from the left
        float a, b, z, w2, h2; if (L[i].kind != OV_BUTTON || c3_mapkey_is(&L[i]) || (i != ctl && dm_overlay_off(layout, i)) || !custom_place(layout, i, &a, &b, &z)) continue;
        c3_drawn(&L[i], z, &w2, &h2); int j = n++; while (j > 0 && k[j - 1].x > a) { k[j] = k[j - 1]; j--; }
        k[j].i = i; k[j].moved = 0; k[j].x = a; k[j].y = b; k[j].w = w2 / wide; k[j].h = h2; }
    for (int j = 0; j < n; j++) {
        float w = k[j].w;
        if (k[j].x + w > m[0] && k[j].x - w < m[2] + gap && k[j].y + k[j].h > m[1] && k[j].y - k[j].h < m[3]) {   // on the minimap: under it if its middle is, on the border if it is mostly there, else beside it
            if (k[j].y >= m[3]) k[j].y = m[3] + 0.009f + k[j].h;
            else if (k[j].x < m[0] && m[0] - gap - 2 * w >= 0) k[j].x = m[0] - gap - w;
            else { k[j].x = m[2] + gap + w; k[j].moved = 1; } }
        for (int q = 0; q < j; q++) if (k[q].moved && fabsf(k[q].x - k[j].x) < k[q].w + w && fabsf(k[q].y - k[j].y) < k[q].h + k[j].h) {   // on a key moved before: after it
            k[j].x = k[q].x + k[q].w + gap + w; k[j].moved = 1; q = -1; }
        if (k[j].i == ctl) { *x = k[j].x; *y = k[j].y; return; } }
}
int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) {
    int own = custom_place(layout, ctl, x, y, s); if (own) c3_beside_map(layout, ctl, x, y, *s); return own;
}
int dm_overlay_custom_ver(void) { return atomic_load(&g_cust_ver); }
// patch-c3gone1 (NxBridge, Crysis 3): on the game's pad some controls are gone altogether, from play and from the layout editor too (not drawn, not touchable):
// the ones in the wheel (they are in the wheel), and DM_C3_GONE (names separated by commas; default "ls,stick_r,dpad": the run button, the old right stick,
// the d-pad; "none" = none). The menus' pads keep them (the d-pad answers there)
static int c3_gone_named(int ctl) {
    static _Atomic int init; static unsigned char m[DM_AOV_N];
    if (!atomic_load(&init)) {
        const char *e = getenv("DM_C3_GONE"); if (!e) e = "ls,stick_r,dpad";
        for (const char *q = e; *q; ) { char nm[32]; int len = 0; while (*q == ',' || *q == ' ') q++; while (q[len] && q[len] != ',' && q[len] != ' ') len++;
            if (len && len < (int)sizeof nm) { memcpy(nm, q, (size_t)len); nm[len] = 0; int c = ctl_named(nm); if (c >= 0 && OV_LAYOUTS[0][c].kind != OV_MENU) m[c] = 1; }
            q += len; }
        atomic_store(&init, 1);
    }
    return m[ctl];
}
int dm_c3_jcswipe_on(void);   // (c3jcs1) below
// (c3gren1) the user: the weapons key (X) on the pad already throws a grenade with a double tap, so the separate grenade key is not needed there: with X out of the
// wheel (or the cross off) the grenade key leaves the game's pad and X wears a small grenade in its corner; with X in the wheel (no double tap) the grenade key is back.
// The editor still shows and places it. DM_C3_GREN_AUTO=0: as before (both keys)
static int c3_ctl_of(uint64_t bit) { for (int i = 0; i < OV_N; i++) if (OV_LAYOUTS[0][i].kind == OV_BUTTON && OV_LAYOUTS[0][i].btn == bit) return i; return -1; }
int dm_c3_gren_x(void);
int dm_c3_gren_x(void) {   // the X control's index while the rule is on (X on the pad, the grenade key gone), else -1
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_GREN_AUTO"); on = !(e && !atoi(e)); }
    if (!on || !dm_is_c3() || atomic_load(&g_cset) != 0 || atomic_load(&g_edit)) return -1;
    int xi = c3_ctl_of(DM_BTN_X), gi = c3_ctl_of(DM_C3_BTN_GRENADE); if (xi < 0 || gi < 0) return -1;
    if (atomic_load(&g_cust[0][dm_overlay_layout()][xi][3])) return -1;   // X hidden by the player: the grenade key stays
    if (!dm_c3_cross_off() && (whl_has(0, xi) || whl_has(0, gi))) return -1;   // (the grenade in the wheel: it has its own place, no small one on X)
      // X in the wheel: no double tap, the grenade key stays
    return xi;
}
int dm_c3_x_in_cross(void);
int dm_c3_x_in_cross(void) {   // (c3bomba1) the weapons key (X) is in the wheel: no double tap there, the bomb has its own key
    int xi = c3_ctl_of(DM_BTN_X), gi = c3_ctl_of(DM_C3_BTN_GRENADE); if (!dm_is_c3() || xi < 0 || gi < 0) return 0;
    // the user: the grenade in the wheel and X on the pad: the hint showed and lit X. Whenever the grenade has a place of its own (the wheel, or its key while X is in the wheel or hidden) it is the one asked for
    if (atomic_load(&g_cust[0][dm_overlay_layout()][xi][3]) && (dm_c3_cross_off() || !whl_has(0, xi))) return 1;
    if (dm_c3_cross_off() || (!whl_has(0, xi) && !whl_has(0, gi))) return 0;
    return whl_has(0, gi) || !atomic_load(&g_cust[0][dm_overlay_layout()][gi][3]);   // (the bomb's key hidden by the player: the cross blinks as before)
}
int dm_overlay_gone(int layout, int ctl) {   // gfx_vk_present.c skips these, in play and in the editor
    (void)layout; if (ctl < 0 || ctl >= OV_N) return 0;
    if (atomic_load(&g_cset) == 4) { const ov_ctl *c = &OV_LAYOUTS[0][ctl]; int k = ov_c3_car(c);   // (c3auto) only the vehicle's keys. The user: go, brake and get out are enough, the two guns and the seats (c3auto2, c3auto4, c3auto5: no hint of the game ever asks for them); the others come when the game's hint asks for them, and stay until the player gets out (the editor shows them all)
        uint32_t dm_c3_car_keys(void); if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_NIGHTVIS) return 0;   // (c3auto3) the user: night vision was missing in the vehicle
        return c->kind != OV_STICK_L && c->kind != OV_MENU && (k < 0 || (k != 0 && k != 1 && k != 3 && k != 4 && k != 6 && k != 7 && !atomic_load(&g_edit) && !(dm_c3_car_keys() & c->btn))); }
    if (atomic_load(&g_cset) != 0) return 0;
    { float m[4]; if (!atomic_load(&g_edit) && c3_mapkey_is(&OV_LAYOUTS[0][ctl]) && c3_maptap(m)) return 0; }   // (c3hud1) the visor key is on the minimap's corner: shown there although the wheel has it
    if (OV_LAYOUTS[0][ctl].kind == OV_BUTTON && OV_LAYOUTS[0][ctl].btn == DM_C3_BTN_GRENADE && dm_c3_gren_x() >= 0) return 1;   // (c3gren1) X does the grenade (double tap)
    if (dm_c3_jcswipe_on()) { const ov_ctl *c = &OV_LAYOUTS[0][ctl]; if (c->kind == OV_BUTTON && c->btn == DM_BTN_A) return 1; }   // (c3edabb1: in the editor too, the one jump / crouch key has no crouch key to place) (c3jcs5) the user: with the cross off the crouch key was back (the cross's rule came first)
    if (dm_c3_cross_off()) {   // (c3cross1) Action cross: No: the cross is not drawn and what was in it is back on the pad as plain keys (c3cross2: in the editor too, so they can be placed)
        const ov_ctl *c0 = &OV_LAYOUTS[0][ctl]; if (c0->kind == OV_BUTTON && c0->btn == DM_C3_BTN_WHEEL) return 1;
        return c3_gone_named(ctl);
    }
    if (!dm_c3_sw(C3SW_SWIPE)) {   // nx2arm-c3: the swipe off: its button goes, its actions are back on the pad
        const ov_ctl *c = &OV_LAYOUTS[0][ctl]; if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_WHEEL) return 1;
        return c3_gone_named(ctl);
    }
    return c3_gone_named(ctl) || whl_has(atomic_load(&g_edit) ? 1 : 0, ctl);
}
int dm_c3_ask_armour(void) __attribute__((weak));   // loader.c
int dm_overlay_hidden(int layout, int ctl) {
    // (c3corazza1) the armour key is hidden while the armour is automatic, but the tutorial waits for a press of it: shown and touchable while the game's message asks for it
    if (ctl >= 0 && ctl < OV_N && layout >= 0 && layout <= 1 && OV_LAYOUTS[layout][ctl].kind == OV_BUTTON && OV_LAYOUTS[layout][ctl].btn == DM_BTN_L && !atomic_load(&g_edit) && atomic_load(&g_cset) == 0
        && dm_c3_ask_armour && dm_c3_ask_armour()) return 0;
    return layout >= 0 && layout <= 1 && ctl >= 0 && ctl < OV_N
        && (atomic_load(&g_cust[atomic_load(&g_edit) ? 1 : 0][layout][ctl][3]) || (OV_LAYOUTS[layout][ctl].kind == OV_MENU && !atomic_load(&g_menu_btn))
              // (c3cross1) the cross off no longer hides the Left, Right and Down keys: they are plain keys on the pad (the fire mode's three bullets, ...)
            || dm_overlay_gone(layout, ctl)   // (patch-c3wsel1 / c3gone1) in the wheel, or gone: not on the game's pad
            || (ov_c3_hub_on() && OV_LAYOUTS[layout][ctl].kind == OV_BUTTON && (OV_LAYOUTS[layout][ctl].btn == DM_BTN_PLUS || (atomic_load(&g_cset) == 0 && OV_LAYOUTS[layout][ctl].btn == DM_BTN_MINUS))));   // (patch-c3hub2: + in every pad, − on the game's)   // (patch-c3hub1) + and − are in the gear's row on the game's pad
}
int dm_overlay_off(int layout, int ctl) {
    if (!atomic_load(&g_edit)) return dm_overlay_hidden(layout, ctl);
    // (c3edpad3) the user: the gear, + and the suit's - are the HUD's, not keys to place: + (every pad) and - (the game's) are in the gear's row, so not in the editor; the gear stays where it is (ctl_at)
    if (ov_c3_hub_on() && layout >= 0 && layout <= 1 && ctl >= 0 && ctl < OV_N && OV_LAYOUTS[layout][ctl].kind == OV_BUTTON
        && (OV_LAYOUTS[layout][ctl].btn == DM_BTN_PLUS || (atomic_load(&g_cset) == 0 && OV_LAYOUTS[layout][ctl].btn == DM_BTN_MINUS))) return 1;
    // nx2arm-c3: in a menu's editor a control the player hid is not drawn nor touchable (like the ones gone from the game's pad); the one just hidden stays chosen, so Show still undoes it
    return atomic_load(&g_cset) != 0 && layout >= 0 && layout <= 1 && ctl >= 0 && ctl < OV_N && atomic_load(&g_cust[1][layout][ctl][3]);
}
float dm_overlay_opacity(void) { return atomic_load(&g_set_opacity) / 100.0f; }
static _Atomic int *cust_of(int set, int l, int i) { return OV_LAYOUTS[l][i].kind == OV_MENU && ov_c3_hub_on() ? g_custs[0][set][l][i] : g_cust[set][l][i]; }   // (c3edpad2) the gear has one place, in every pad the game's (dm_overlay_custom): moved from another pad, it did not move
static void cust_place(int set, int l, int i, float x, float y) { _Atomic int *c = cust_of(set, l, i); atomic_store(&c[0], 1 + (int)lroundf(x * 10000)); atomic_store(&c[1], 1 + (int)lroundf(y * 10000)); }
static int64_t c3_macro_pressed(uint64_t bit);   // (patch-c3act1, below)
static _Atomic int64_t g_wh_t0;   // (patch-c3wheel1, below) when the finger on the wheel went down, 0 = none
int64_t dm_c3_btn_down(uint64_t bit);
int64_t dm_c3_btn_down(uint64_t bit) { return bit && bit < 1u << 16 ? atomic_load(&g_press_t[__builtin_ctzll(bit)]) : 0; }   // (c3jcs7) a Switch button held now, whatever control sends it (the jump key's swipe sends the crouch, A)
static _Atomic int g_bk_lit; static _Atomic int64_t g_bk_t;   // (below)
int64_t dm_overlay_pressed(int ctl, uint64_t bit) {
    if (ctl < 0 || ctl >= OV_N) return 0;
    if (atomic_load(&g_bk_lit) == ctl) return atomic_load(&g_bk_t);   // (c3frecce2) the bow's key while its finger is down
    if (OV_CTLS[ctl].kind == OV_BUTTON && OV_CTLS[ctl].btn == DM_C3_BTN_WHEEL) return atomic_load(&g_wh_t0);   // (patch-c3wheel1) lit while held
    if (OV_CTLS[ctl].kind == OV_BUTTON && (OV_CTLS[ctl].btn & DM_C3_MACROS)) return c3_macro_pressed(OV_CTLS[ctl].btn);   // (patch-c3act1)
    if (OV_CTLS[ctl].kind == OV_MENU) return atomic_load(&g_menu_t);
    if (OV_CTLS[ctl].kind == OV_STICK_L || OV_CTLS[ctl].kind == OV_STICK_R) return atomic_load(&g_stick_t[OV_CTLS[ctl].kind == OV_STICK_R]);
    if (OV_CTLS[ctl].kind == OV_BUTTON) bit = OV_CTLS[ctl].btn;
    return bit && bit < 1u << 16 ? atomic_load(&g_press_t[__builtin_ctzll(bit)]) : 0;
}
static int g_dpi;   // the display's density (AConfiguration), 0 = unknown
int dm_overlay_dpi(void) { return g_dpi; }
float dm_overlay_scale(void) {
    static int last_w = -1, last_h = -1, last_x = -1; static float s = 1;
    ANativeWindow *w = phone_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, h = w ? ANativeWindow_getHeight(w) : 0, ext = dm_external_active();
    if (h != last_h || ww != last_w || ext != last_x) { last_w = ww; last_h = h; last_x = ext; s = 1;   // (the width picks the layout, whose buttons are sized for its form factor)
        { float y0, bh; if (ov_band((float)ww, (float)h, &y0, &bh)) h = (int)bh; }   // (the band under the picture is the gamepad's window: overlay_layout.h ov_band)
        float face = 0.1f; const ov_ctl *L = OV_CTLS; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_A) face = L[i].w;   // A's width, in window heights
        if (h > 0 && g_dpi > 0 && g_dpi < 0xfffe) { float mm = face * (float)h / (float)g_dpi * 25.4f; s = OV_MIN_MM / mm; if (s < 1) s = 1; if (s > 1.45f) s = 1.45f; s = ov_fit_scale(OV_CTLS, (float)ww, (float)h, s); }   // (no further than the controls fit the window)
        LOG("[overlay] window %dx%d, density %d dpi: face buttons %.1f mm, controls x%.2f", ww, h, g_dpi, h > 0 && g_dpi > 0 && g_dpi < 0xfffe ? face * h / g_dpi * 25.4f : 0, s); }
    return s;
}
void dm_overlay_knob(int stick, float *dx, float *dy) { *dx = atomic_load(&g_knob[stick][0]) / 10000.0f; *dy = atomic_load(&g_knob[stick][1]) / 10000.0f; }
static _Atomic int g_stick_at[2][2];   // Stick area half screen: a held stick's centre, x + 1, y + 1 in 1/10000 of the window's width and height (0 = at its place)
int dm_overlay_stick_zone(void) { return atomic_load(&g_set_zone); }
int dm_overlay_stick_at(int stick, float W, float H, float b[4]) {
    int x = atomic_load(&g_stick_at[stick & 1][0]), y = atomic_load(&g_stick_at[stick & 1][1]);
    if (!x || !y) return 0;
    b[0] = (x - 1) / 10000.0f * W; b[1] = (y - 1) / 10000.0f * H; return 1;
}
static void stick_at_clear(void) { for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_stick_at[s][a], 0); }
// Geometry and state come from the same tables and saved settings as native hit-testing.
JNIEXPORT jfloatArray JNICALL Java_org_nx2a_ExternalActivity_externalOverlay(JNIEnv *env, jclass cls, jint width, jint height) {
    (void)cls;
    if (width <= 0 || height <= 0) return NULL;
    int layout = ov_layout_for_size(width, height);
    jfloat values[6 + OV_N * 9];
    int state = dm_menu_state();
    values[0] = layout; values[1] = dm_overlay_scale(); values[2] = dm_overlay_opacity(); values[3] = state < 0 ? -1 : state & 0xffffff;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &OV_LAYOUTS[layout][i]; float b[4], kx = 0, ky = 0;
        ov_box(c, (float)width, (float)height, b);
        if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) { dm_overlay_knob(c->kind == OV_STICK_R, &kx, &ky); dm_overlay_stick_at(c->kind == OV_STICK_R, (float)width, (float)height, b); }
        uint64_t held = 0;
        if (c->kind == OV_DPAD) { for (int d = 0; d < 4; d++) if (dm_overlay_pressed(i, OV_DPAD_BITS[d])) held |= 1u << d; }
        else if (dm_overlay_pressed(i, 0)) held = 1;
        jfloat *v = &values[4 + i * 9];
        // v[0] = -1: hidden by the player (ExternalActivity draws nothing of it). The menu button stays: the second screen's own way to the menu, beside the game
        v[0] = ov_off(c) && c->kind != OV_MENU ? -1 : c->kind; v[1] = b[0]; v[2] = b[1]; v[3] = b[2]; v[4] = b[3]; v[5] = (jfloat)held; v[6] = kx; v[7] = ky; v[8] = ov_cscale(c);
    }
    values[4 + OV_N * 9] = dm_overlay_visible();
    values[5 + OV_N * 9] = OVM_VIEW_ROWS;   // the menu's rows (ExternalActivity's drawMenu and drawEditor: the panel's height and fit)
    jfloatArray out = (*env)->NewFloatArray(env, (jsize)(6 + OV_N * 9));
    if (out) (*env)->SetFloatArrayRegion(env, out, 0, (jsize)(6 + OV_N * 9), values);
    return out;
}
static int g_ptr_ctl[32];   // pointer id → control index + 1 (0 = the touch screen)
static float g_ptr_origin[32][2];
int dm_c3_solo(void);
int dm_c3_tab_on(void) {   // nx2arm-c3 (c3tab1): in play, with our flat HUD and no health bar (DM_C3_TAB=0 off): the tab at the top centre is the menu button
    static int on = -1;
    if (on < 0) { const char *p = getenv("DM_C3_HUD_HP"); on = !(p && atoi(p)); }   // (c3menu1: the tab and the HUD's style are the menu's, live)
    return on && dm_c3_tabst() == 0 && dm_c3_hstyle() == 0 && dm_c3_ctx_mask() == ~0u && !atomic_load(&g_edit) && (!atomic_load(&g_menu) || dm_c3_solo());
}
int dm_c3_jcswipe_on(void);
// (c3aree1) Crysis 3's phone pad: a touch counts where the key is drawn, plus a small margin. Before, every key was a circle of its table size, whatever its picture: the corners of the
// square tiles missed, the cloak's eye and the punch / knife took touches far outside their picture, the fire ring's rim missed. Out: the distance from the picture's edge (negative
// inside), the margin and the half size, in pixels. 0: not a key of this list, the common rule. DM_C3_HITFIT=0: the common rule for all.
// (c3aree2) o: the picture's half width, half height, corners and the margin; the layout editor draws the same shape
static int c3_hit_shape(const ov_ctl *c, const float b[4], float H, float o[4]) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_HITFIT"); on = !(e && !atoi(e)); }
    if (!on || !dm_is_c3() || dm_overlay_layout() != 1 || c->kind != OV_BUTTON || c->w <= 0) return 0;
    float t = fminf(b[2], b[3]), u = b[2] * 2 / c->w, hw, hh, rad, mg = 0.10f; int game = atomic_load(&g_cset) == 0;   // t: the table's half size; u: a window height at this key's size
    const float big = 0.0660f, small = 0.0540f; if (atomic_load(&g_cset) == 4 && ov_c3_car(c) >= 0) { o[0] = o[1] = u * big; o[2] = o[0] * 0.3f; o[3] = fmaxf(o[0] * 0.12f, OV_REACH_MIN * H * dm_overlay_scale() - o[0]); return 1; }   // (c3auto) every key a tile   // the theme's tiles (184 and 150 pixel sprites), half their side
    { int dm_c3_wm_part(uint32_t) __attribute__((weak));   // (c3parti1) the weapon menu's keys with a part's name: wider, as drawn
      if (atomic_load(&g_cset) == 2 && dm_c3_wm_part && c->btn < 0x10000 && dm_c3_wm_part((uint32_t)c->btn)) {
        int dm_c3_icostyle(void); if (dm_c3_icostyle() == 1) { o[0] = u * big * 1.38f * 0.96f; o[1] = u * big * 1.38f * 0.866f; o[2] = o[1] * 0.5f; o[3] = fmaxf(o[1] * mg, OV_REACH_MIN * H * dm_overlay_scale() - o[1]); return 1; }   // (c3esagoni1) a hexagon, gfx_vk_present.c C3P_HEX
        o[0] = u * big * 1.45f; o[1] = u * big * 0.90f; o[2] = o[1] * 0.3f; o[3] = fmaxf(o[1] * mg, OV_REACH_MIN * H * dm_overlay_scale() - o[1]); return 1; } }
    switch (c->btn) {
    case DM_BTN_B: if (game && dm_c3_jcswipe_on()) { hw = t * 0.94f; hh = t * 1.52f; rad = t * 0.25f; mg = 0.55f; break; }   // (c3unico4: as long as its picture, gfx_vk_present.c C3T_K)
          // TAP / SWIPE and the arrows: one tall key, a wide margin (c3unico1: 0.20 let a touch a little off turn the view; only this one key, the two apart have their own line)
        hw = hh = u * big; rad = hw * 0.3f; break;
    case DM_BTN_A: case DM_BTN_X: case DM_BTN_Y: case DM_BTN_L: case DM_BTN_ZL: case DM_C3_BTN_USE: hw = hh = u * big; rad = hw * 0.3f; break;   // (USE: the editor only)
    case DM_BTN_R: if (game && dm_c3_cloakst() == 0) { hw = hh = u * 0.0467f; rad = hw * 0.26f; mg = 0.20f; break; }   // (c3aree4) the eye on its square key (it was a ring, its corners missed)
        hw = hh = u * big; rad = hw * 0.3f; break;
    case DM_BTN_ZR: if (!game) return 0;
        hw = hh = rad = t * 1.17f; mg = 0.03f; break;   // the fire ring: hardly any margin (a stray touch shoots)
    case DM_BTN_RS: if (!game) return 0;
        hw = hh = u * 0.0488f; rad = hw * 0.3f; mg = 0.20f; break;   // (c3melee1) a tile now, in both looks (a 136 pixel sprite)
    case DM_C3_BTN_WHEEL: { int dm_c3_icostyle(void); if (dm_c3_icostyle() == 1) { hw = hh = u * 0.0641f; rad = hw * 0.3f; break; } }   // the Nanosuit look's is a square key: two of its corners missed
        hw = hh = rad = t * 0.77f; mg = 0.10f; break;   // the cross's ring
    case DM_C3_BTN_GRENADE: case DM_C3_BTN_NIGHTVIS: case DM_C3_BTN_WEAPONMENU: hw = hh = u * small; rad = hw * 0.3f; break;
    case DM_BTN_UP: case DM_BTN_DOWN: case DM_BTN_LEFT: case DM_BTN_RIGHT: hw = hh = u * (game ? big : small);   // (c3aree4) in play they are drawn on the large tile: their outer half millimetre missed
        rad = hw * 0.3f; break;
    default: return 0;
    }
    // in play the small keys (the cross, night vision, the grenade, the fire mode, the visor on the map) took touches 6 mm wide on a 6.3" phone: every key but the fire one now takes at least 9 mm, the picture unchanged
    float least = game && c->btn != DM_BTN_ZR ? 0.068f : OV_REACH_MIN;
    o[0] = hw; o[1] = hh; o[2] = rad; o[3] = fmaxf(fminf(hw, hh) * mg, least * H * dm_overlay_scale() - fminf(hw, hh)); return 1;
}
static int c3_hit_fit(const ov_ctl *c, const float b[4], float H, float dx, float dy, float *d, float *reach, float *m) {
    float o[4]; if (!c3_hit_shape(c, b, H, o)) return 0;
    *m = fminf(o[0], o[1]); *d = ov_box_sdf(dx, dy, o[0], o[1], o[2]); *reach = o[3]; return 1;
}
int dm_c3_hit_area(int i, float W, float H, float o[3]);
int dm_c3_hit_area(int i, float W, float H, float o[3]) {   // gfx_vk_present.c, the editor: where control i takes a touch, the margin included (half width, half height, corners); 0: the common rule
    float b[4], q[4]; if (i < 0 || i >= OV_N) return 0;
    ov_box(&OV_CTLS[i], W, H, b); if (!c3_hit_shape(&OV_CTLS[i], b, H, q)) return 0;
    o[0] = q[0] + q[3]; o[1] = q[1] + q[3]; o[2] = q[2] + q[3]; return 1;
}
// (c3righe1) the user: the suit menu's three packages are pressed where they are: a finger on a row holds its key (X, Y or B) as long as it stays, a tap loads the package, two seconds store it.
// The film is 1280 x 720, whole and in the middle of the game's picture (measured on a 20:9 picture: the rows from 920 to 1197, 403 to 577); a control in the way comes first. DM_C3_ROWS=0: off
int dm_c3_suit_menu(void) __attribute__((weak));   // loader.c
static int c3_row_at(float u, float v, float shape) {   // u, v: in the picture, 0..1; shape: the picture's own width over height. 0..2, -1 none
    float k = fminf(1.f, shape * 9 / 16), fx = 640 + (u - 0.5f) * shape / k * 720, fy = 360 + (v - 0.5f) / k * 720;
    return fx < 910 || fx >= 1204 || fy < 400 || fy >= 583 ? -1 : fy < 461 ? 0 : fy < 521 ? 1 : 2;
}
static uint64_t c3_suit_row(float x, float y, float W, float H) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_ROWS"); en = !(e && !atoi(e)); } if (!en || !dm_is_c3() || !dm_c3_suit_menu || !dm_c3_suit_menu() || !dm_overlay_visible()) return 0;
    float p[4] = {0, 0, 1, 1}; if (dm_picture_rect) dm_picture_rect(p); if (p[2] <= 0 || p[3] <= 0) { p[0] = p[1] = 0; p[2] = p[3] = 1; }
    int a = dm_c3_aspect(), r = c3_row_at((x / W - p[0]) / p[2], (y / H - p[1]) / p[3], a == 1 ? 16.f / 9 : a == 2 ? 1.6f : 20.f / 9);
    static int n; if (n++ < 100) LOG("[c3righe] a touch at %.3f %.3f of the picture: row %d", (x / W - p[0]) / p[2], (y / H - p[1]) / p[3], r + 1);
    return r < 0 ? 0 : r == 0 ? DM_BTN_X : r == 1 ? DM_BTN_Y : DM_BTN_B;
}
static int ctl_at(float x, float y, float W, float H) {   // the control under (x, y) in pixels, -1 if none (in the layout editor: every control, shown or not)
    if (dm_overlay_visible() && dm_c3_ctx_mask() == ~0u && !dm_c3_car_pad() && !atomic_load(&g_edit) && !atomic_load(&g_menu)) {   // nx2arm-c3 (c3mapcloak1): a touch on the minimap is the cloak key (R)
        float m[4]; if (c3_maptap(m) && x >= m[0] * W && x < m[2] * W && y >= m[1] * H && y < m[3] * H)
            for (int i = 0; i < OV_N; i++) if (c3_mapkey_is(&OV_CTLS[i])) return i;   // (c3hud1: the visor, or R the cloak; L is the armour)
    }
    if (dm_c3_tab_on() && dm_overlay_visible()) { float r[4]; ov_c3_tab_rect(W, H, r);   // (c3tab1) a touch on the tab: the menu button
        if (x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3] + H * 0.02f) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && !ov_off(&OV_CTLS[i])) return i; }
    int best = -1, vis = atomic_load(&g_edit) ? 1 : dm_overlay_visible(), shown = vis == 1; float bd = 1e9f;
    if (!vis) return -1;   // no overlay: every touch is the game's
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &OV_CTLS[i]; if (!shown && c->kind != OV_MENU) continue;   // hidden: only the menu button answers
        if (ov_off(c)) continue;   // hidden by the player in the layout editor
        if (atomic_load(&g_edit) && c->kind == OV_MENU && ov_c3_hub_on()) continue;   // (c3edpad3)
        if (atomic_load(&g_edit) && dm_overlay_gone(dm_overlay_layout(), i)) continue;   // (patch-c3gone1) gone: not even in the editor
        if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_USE && !atomic_load(&g_edit)) continue;   // (patch-c3sep2) the USA hand's place: only the pop-up answers there
        { uint32_t cm = dm_c3_ctx_mask(); int ed = atomic_load(&g_edit);   // (patch-c3ctx1 / c3ctx3) not on this context's pad: in play unless the game asks for it; in the editor, that pad's buttons only
          if (!ov_c3_ctx_shows(c, cm) && (ed || ov_c3_arrow(c) || !(c->kind == OV_BUTTON && (dm_c3_hint_asked() & c->btn)))) continue; }   // (patch-c3sep2: not the arrows)
        float b[4]; ov_box(c, W, H, b);
        float d = ov_sdf(c, b, x - b[0], y - b[1]), reach = ov_reach(c, b, H), m = fminf(b[2], b[3]);
        (void)c3_hit_fit(c, b, H, x - b[0], y - b[1], &d, &reach, &m);   // (c3aree1)
        float v = (d + m) / (m + reach); if (d > 0 && dm_is_c3()) v += 1;   // a touch on a key's picture is that key's: another one's margin never takes it
        if (d < reach && v < bd) { bd = v; best = i; }   // between two, the one the touch is deeper into, for its size
    }
    if (best < 0 && shown && dm_c3_jcswipe_on()) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && OV_CTLS[i].btn == DM_BTN_B && !ov_off(&OV_CTLS[i])) {   // (c3giro9) the jump's arrows:
        float b[4]; ov_box(&OV_CTLS[i], W, H, b); if (fabsf(x - b[0]) < b[2] * 0.9f && y - b[1] > b[3] * -2.9f && y - b[1] < b[3] * 2.5f) return i; break; }   // (c3unico2: 2.0 both ways; touches just above and below it turned the view)   // a tall column, where nothing else is
    // (c3tabtocco1) the lower tab is hard to hit at the screen's very edge: where no key answers, a touch under it and beside it counts too (0.16 of the height, 0.06 more each side)
    if (best < 0 && dm_c3_tab_on() && dm_overlay_visible()) { float r[4]; ov_c3_tab_rect(W, H, r);
        if (x >= r[0] - H * 0.06f && x < r[0] + r[2] + H * 0.06f && y >= 0 && y < H * 0.16f) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && !ov_off(&OV_CTLS[i])) return i; }
    // (c3tabtocco2) the same for the gear alone (menus, films, the other looks of the top HUD): 0.13 of the height each side of its centre, 0.10 above and below
    if (best < 0 && dm_is_c3() && !dm_c3_tab_on() && !atomic_load(&g_edit) && !atomic_load(&g_menu)) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && !ov_off(&OV_CTLS[i])) {
        float b[4]; ov_box(&OV_CTLS[i], W, H, b); int play = shown && dm_c3_ctx_mask() == ~0u;   // (c3ingr1) the user: with the bars the gear is hard to reach: in play the whole of the bars' place counts, as the tab's does
        if (fabsf(x - b[0]) < H * (play ? 0.26f : 0.13f) && fabsf(y - b[1]) < H * (play ? 0.135f : 0.10f)) return i; break; }
    if (shown && !atomic_load(&g_edit) && (best < 0 || (OV_CTLS[best].kind == OV_BUTTON && (OV_CTLS[best].btn & (DM_BTN_A | DM_BTN_B | DM_BTN_X | DM_BTN_Y))))) {
        uint64_t pair = ov_face_combo(OV_CTLS, x, y, W, H);
        if (pair) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && (OV_CTLS[i].btn & pair)) return i;
    }
    return best;
}
// dragging the menu button: the pointer holding it, whether it has moved past OV_DRAG_SLOP, where it went down and the finger's offset from the button's centre
static struct { int id, moved; float x0, y0, gx, gy; } g_drag = {-1};
static void menu_grab(int id, const ov_ctl *m, float x, float y, float W, float H) {
    float b[4]; ov_box(m, W, H, b);
    g_drag.id = id; g_drag.moved = 0; g_drag.x0 = x; g_drag.y0 = y; g_drag.gx = b[0] - x; g_drag.gy = b[1] - y;
}
static void menu_drag(const ov_ctl *m, float x, float y, float W, float H) {   // the button follows the finger once it has moved, kept whole on the screen
    { float fx, fy; if (c3_hub_fixed(&fx, &fy)) return; }   // (patch-c3hub2) the gear stays put: a finger that slides on it is still a tap
    if (!g_drag.moved && hypotf(x - g_drag.x0, y - g_drag.y0) < OV_DRAG_SLOP * H) return;
    g_drag.moved = 1;
    float b[4]; ov_box(m, W, H, b);
    float fx, fy; ov_drag_place(x + g_drag.gx, y + g_drag.gy, b[2], b[3], W, H, 0, &fx, &fy); int l, i = ov_index(m, &l);   // (against the band under the picture, if any)
    cust_place(0, l, i, fx, fy); atomic_fetch_add(&g_cust_ver, 1);
}

// ---- controllers attached: InputDevice's list, read once a second through JNI (a code-less NativeActivity has no InputManager listener). A device counts
// when it is a gamepad or a joystick and not virtual (the tablet's own keys, touch screen and pen are neither), and once it has sent input: Xiaomi phones
// keep a system device "uinput-xiaomi" attached for good that says it is a gamepad (issues #22, #210). The count controls vibration routing.
// When the last used controller goes, the overlay can return and vibration returns to the phone ----
static _Atomic int g_fps_ver, g_menu_tab, g_menu_hi, g_menu_scroll, g_solo;   // (defined below)
void dm_overlay_redraw(void);
static void c3_pads_changed(void) {   // (c3pad1) the touch rows go or come back: the open menu is drawn again, from the top, its tab and highlighted row on ones that are there
    if (!dm_is_c3()) return;
    if (atomic_load(&g_menu_tab) >= ovm_tabs()) atomic_store(&g_menu_tab, 0);
    atomic_store(&g_solo, 0); atomic_store(&g_menu_scroll, 0); atomic_store(&g_menu_hi, -1); atomic_fetch_add(&g_fps_ver, 1); dm_overlay_redraw();
}
int dm_menu_pad(void) { return dm_is_c3() && atomic_load(&g_pads) > 0; }
int dm_menu_pad_row(int item) {   // (c3pad1) overlay_layout.h: the row shown for one of the table's while a controller plays, -1 none: those that count only for the touch keys are not there, nor the HUD and the silent kill (the game's own)
    if (item == OVM_C3_SHAPE && !g_c3_exported) return -1;   // (c3forma1) the app's start page has it
    if (item == OVM_C3_BOW && dm_is_c3() && !dm_c3_sw(C3SW_ZL)) return -1;   // (c3menu10) it counts only with the aim locked by a tap: there only then
    if (!dm_menu_pad()) return item == OVM_PAD && dm_is_c3() ? -1 : item;   // (c3pad4) the face buttons row: with a controller only
    switch (item) {
    case OVM_EDIT: case OVM_OPACITY: case OVM_C3_RUN: case OVM_C3_SENS: case OVM_C3_SENSA: case OVM_HAPT:
    case OVM_C3_ZL: case OVM_C3_BOW: case OVM_C3_ARR: case OVM_C3_AA: case OVM_C3_SLOW: case OVM_C3_USE: case OVM_C3_SKP: case OVM_C3_KD:
    case OVM_C3_HSTYLE: case OVM_C3_HUDPOS: case OVM_C3_ACT: case OVM_C3_HINTS: return -1;   // (nothing is left of the CRYSIS and HUD tabs: ovm_tabs)
    default: return item;
    }
}
static void c3_pad_start(JNIEnv *E) {   // (c3pad1) is a controller attached as the game starts? Asked once, before the game's thread. Nothing has come from it yet (pad_watch counts only used ones), so what is no
    // real controller is told by what it is: it must have sticks, and an id of its own (Xiaomi's "uinput-..." and other system devices say they are gamepads, issues #22, #210). DM_C3_PAD=0 / 1 (env.txt): never / always
    const char *e = getenv("DM_C3_PAD"); if (!dm_is_c3()) return;
    if (e && *e) { g_c3pad0 = atoi(e) > 0; LOG("[c3pad] DM_C3_PAD=%s", e); return; }
    jclass c = (*E)->FindClass(E, "android/view/InputDevice"); if (jx(E) || !c) return;
    jmethodID ids = (*E)->GetStaticMethodID(E, c, "getDeviceIds", "()[I"), get = (*E)->GetStaticMethodID(E, c, "getDevice", "(I)Landroid/view/InputDevice;"), src = (*E)->GetMethodID(E, c, "getSources", "()I"),
        virt = (*E)->GetMethodID(E, c, "isVirtual", "()Z"), name = (*E)->GetMethodID(E, c, "getName", "()Ljava/lang/String;"), ven = (*E)->GetMethodID(E, c, "getVendorId", "()I"), prod = (*E)->GetMethodID(E, c, "getProductId", "()I");
    if (jx(E) || !ids || !get || !src || !virt || !name || !ven || !prod) { LOG("[c3pad] [RED] InputDevice cannot be asked: started as without a controller"); return; }
    jintArray arr = (*E)->CallStaticObjectMethod(E, c, ids); if (jx(E) || !arr) return;
    jsize n = (*E)->GetArrayLength(E, arr); jint *v = (*E)->GetIntArrayElements(E, arr, NULL);
    for (jsize i = 0; v && i < n; i++) {
        jobject d = (*E)->CallStaticObjectMethod(E, c, get, v[i]); if (jx(E) || !d) continue;
        jint s = (*E)->CallIntMethod(E, d, src), a = (*E)->CallIntMethod(E, d, ven), b = (*E)->CallIntMethod(E, d, prod); jboolean vi = (*E)->CallBooleanMethod(E, d, virt);
        if (!jx(E) && !vi && (s & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
            jstring js = (*E)->CallObjectMethod(E, d, name); const char *nm = !jx(E) && js ? (*E)->GetStringUTFChars(E, js, NULL) : NULL;
            int real = (a || b) && !(nm && !strncmp(nm, "uinput", 6)); if (real) g_c3pad0 = 1;
            LOG("[c3pad] at the start: %s (sources 0x%x, %04x:%04x): %s", nm ? nm : "?", s, a, b, real ? "a controller" : "a system device, not counted");
            if (nm) (*E)->ReleaseStringUTFChars(E, js, nm);
            if (js) (*E)->DeleteLocalRef(E, js);
        }
        (*E)->DeleteLocalRef(E, d);
    }
    if (v) (*E)->ReleaseIntArrayElements(E, arr, v, JNI_ABORT);
    (*E)->DeleteLocalRef(E, arr); (*E)->DeleteLocalRef(E, c);
    LOG("[c3pad] this run: %s", g_c3pad0 ? "controller (the game's own HUD, hints and silent kill)" : "touch");
}
static void *pad_watch(void *a) {
    JavaVM *vm = a; JNIEnv *E; pthread_setname_np(pthread_self(), "padwatch");
    if ((*vm)->AttachCurrentThread(vm, &E, NULL) != JNI_OK) { LOG("[RED] [input] cannot attach to the Java VM: attached controllers are not watched"); return NULL; }
    jclass cID = (*E)->FindClass(E, "android/view/InputDevice");
    jmethodID mIds = cID ? (*E)->GetStaticMethodID(E, cID, "getDeviceIds", "()[I") : NULL, mGet = cID ? (*E)->GetStaticMethodID(E, cID, "getDevice", "(I)Landroid/view/InputDevice;") : NULL;
    jmethodID mSrc = cID ? (*E)->GetMethodID(E, cID, "getSources", "()I") : NULL, mVirt = cID ? (*E)->GetMethodID(E, cID, "isVirtual", "()Z") : NULL;
    jmethodID mName = cID ? (*E)->GetMethodID(E, cID, "getName", "()Ljava/lang/String;") : NULL;
    jmethodID mDesc = cID ? (*E)->GetMethodID(E, cID, "getDescriptor", "()Ljava/lang/String;") : NULL; jx(E);   // optional: the name stands in without it
    jmethodID mVen = cID ? (*E)->GetMethodID(E, cID, "getVendorId", "()I") : NULL, mProd = cID ? (*E)->GetMethodID(E, cID, "getProductId", "()I") : NULL;
    if (jx(E) || !mIds || !mGet || !mSrc || !mVirt || !mName || !mVen || !mProd) { LOG("[RED] [input] InputDevice methods missing: attached controllers are not watched"); return NULL; }
    int prev[16], used[16], np = 0;
    for (;;) {
        int ids[16], on[16], n = 0, nu = 0, in = atomic_load(&g_pad_in);
        jintArray arr = (*E)->CallStaticObjectMethod(E, cID, mIds);
        if (!jx(E) && arr) {
            jsize len = (*E)->GetArrayLength(E, arr); jint *v = (*E)->GetIntArrayElements(E, arr, NULL);
            for (jsize i = 0; v && i < len && n < 16; i++) {
                jobject d = (*E)->CallStaticObjectMethod(E, cID, mGet, v[i]); if (jx(E) || !d) continue;
                jint src = (*E)->CallIntMethod(E, d, mSrc); jboolean virt = (*E)->CallBooleanMethod(E, d, mVirt);
                if (!jx(E) && !virt && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)) {
                    int known = 0, was = 0; for (int k = 0; k < np; k++) if (prev[k] == v[i]) { known = 1; was = used[k]; }
                    ids[n] = v[i]; on[n] = was || v[i] == in; nu += on[n];
                    if (!known) {
                        jstring s = (*E)->CallObjectMethod(E, d, mName); const char *nm = !jx(E) && s ? (*E)->GetStringUTFChars(E, s, NULL) : NULL;
                        jint ven = (*E)->CallIntMethod(E, d, mVen), prod = (*E)->CallIntMethod(E, d, mProd); jx(E);
                        LOG("[input] controller attached: %s (device %d, sources 0x%x, %04x:%04x)", nm ? nm : "?", v[i], src, ven, prod);
                        jstring ds = mDesc ? (*E)->CallObjectMethod(E, d, mDesc) : NULL; const char *dk = !jx(E) && ds ? (*E)->GetStringUTFChars(E, ds, NULL) : NULL;
                        pad_learn(v[i], dk && *dk ? dk : nm ? nm : "");
                        if (dk) (*E)->ReleaseStringUTFChars(E, ds, dk);
                        if (ds) (*E)->DeleteLocalRef(E, ds);
                        if (nm) (*E)->ReleaseStringUTFChars(E, s, nm);
                        if (s) (*E)->DeleteLocalRef(E, s);
                    }
                    if (on[n] && !was) LOG("[input] controller in use (device %d)", v[i]);
                    n++;
                }
                (*E)->DeleteLocalRef(E, d);
            }
            if (v) (*E)->ReleaseIntArrayElements(E, arr, v, JNI_ABORT);
            (*E)->DeleteLocalRef(E, arr);
        }
        for (int k = 0; k < np; k++) { int still = 0; for (int i = 0; i < n; i++) still |= ids[i] == prev[k]; if (!still) { LOG("[input] controller detached (device %d)", prev[k]); pad_gone(prev[k]); } }
        int hadp = atomic_exchange(&g_pads, nu); if (!hadp != !nu) c3_pads_changed();
        if (hadp && !nu) {   // the last one went: the device's motor for rumble
            atomic_store(&g_overlay, 1); dm_haptics_android_device(-1);
            LOG("[input] no controller in use: vibration returns to the phone");
        }
        memcpy(prev, ids, sizeof ids); memcpy(used, on, sizeof on); np = n;
        sleep(1);
    }
    return NULL;
}

// ---- temperatures for the frame rate counter (gfx_vk_present.c ov_fps): read every 2 s while the counter is shown ----
// Battery: the sticky ACTION_BATTERY_CHANGED intent's "temperature" (tenths of a degree), which any app may read. Chip: the hottest of the kernel's
// thermal zones whose type starts with "cpu" or "gpu" and whose temp file the app may read (SELinux keeps them from apps on some phones: then none).
static _Atomic int g_temp_soc = -1000, g_temp_bat = -1000;   // whole degrees C; -1000 = not known
static _Atomic int64_t g_temp_want;                           // when the counter last asked (CLOCK_MONOTONIC ns)
static _Atomic int g_volt_mv = -1;   // the battery's voltage from the sticky intent, millivolts
static _Atomic int g_watt_x100 = -1;   // whole-phone draw from the battery (current x voltage), hundredths of a watt; -1 = not known
int dm_counter_watts(void) { return atomic_load(&g_watt_x100); }
static int sys_long(const char *p, long *v) { FILE *f = fopen(p, "r"); if (!f) return errno ? errno : -1; int ok = fscanf(f, "%ld", v) == 1; fclose(f); return ok ? 0 : -2; }
void dm_counter_temps(int *soc, int *bat) { atomic_store(&g_temp_want, mono_ns()); *soc = atomic_load(&g_temp_soc); *bat = atomic_load(&g_temp_bat); }
static void *temp_watch(void *a) {
    JavaVM *vm = a; JNIEnv *E = NULL; pthread_setname_np(pthread_self(), "tempwatch");
    char zones[64][64]; int nz = 0;
    for (int i = 0; i < 200 && nz < 64; i++) {   // the chip's zones the app can read
        char p[96], t[48] = {0}; snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", i); FILE *f = fopen(p, "r"); if (!f) { if (errno == ENOENT) break; continue; }
        if (!fgets(t, sizeof t, f)) t[0] = 0; fclose(f);
        if (strncmp(t, "cpu", 3) && strncmp(t, "gpu", 3)) continue;
        if (strstr(t, "trip")) continue;   // a trip point's limit, not a sensor (Galaxy Z Fold: cpu-hw-trip-0 always 105000)
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/mode", i); f = fopen(p, "r");
        if (f) { char m[16] = {0}; if (!fgets(m, sizeof m, f)) m[0] = 0; fclose(f); if (!strncmp(m, "disabled", 8)) continue; }   // a zone the kernel does not poll
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", i); f = fopen(p, "r"); if (!f) continue; long v; int ok = fscanf(f, "%ld", &v) == 1; fclose(f);
        if (ok) snprintf(zones[nz++], sizeof zones[0], "%s", p);
    }
    jobject filter = NULL; jmethodID mReg = NULL, mInt = NULL; jobject bm = NULL; jmethodID mProp = NULL;   // bm: the BatteryManager (its current_now property: the app may not read the sysfs file)
    if ((*vm)->AttachCurrentThread(vm, &E, NULL) == JNI_OK) {
        jclass cF = (*E)->FindClass(E, "android/content/IntentFilter"); jmethodID mF = cF ? (*E)->GetMethodID(E, cF, "<init>", "(Ljava/lang/String;)V") : NULL;
        jstring act = (*E)->NewStringUTF(E, "android.intent.action.BATTERY_CHANGED");
        jobject fl = mF && act ? (*E)->NewObject(E, cF, mF, act) : NULL; if (!jx(E) && fl) filter = (*E)->NewGlobalRef(E, fl);
        jclass cA = (*E)->GetObjectClass(E, g_host.activity);
        mReg = cA ? (*E)->GetMethodID(E, cA, "registerReceiver", "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;") : NULL;
        jclass cI = (*E)->FindClass(E, "android/content/Intent"); mInt = cI ? (*E)->GetMethodID(E, cI, "getIntExtra", "(Ljava/lang/String;I)I") : NULL;
        if (jx(E)) mReg = NULL;
        {   jstring sn = (*E)->NewStringUTF(E, "batterymanager"); jmethodID mGS = cA ? (*E)->GetMethodID(E, cA, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
            jobject o = mGS && sn ? (*E)->CallObjectMethod(E, g_host.activity, mGS, sn) : NULL; if (jx(E)) o = NULL;
            jclass cB = (*E)->FindClass(E, "android/os/BatteryManager"); if (jx(E)) cB = NULL;
            jmethodID mp = cB ? (*E)->GetMethodID(E, cB, "getIntProperty", "(I)I") : NULL; if (jx(E)) mp = NULL;
            if (o && mp) { bm = (*E)->NewGlobalRef(E, o); mProp = mp; } }
    }
    LOG("[perf] temperatures for the counter: %d chip zones readable, battery %s", nz, filter && mReg && mInt ? "from the battery intent" : "not readable");
    if (!nz && !(filter && mReg && mInt)) return NULL;
    for (;;) {
        struct timespec d = {2, 0}; nanosleep(&d, NULL);
        if (mono_ns() - atomic_load(&g_temp_want) > 5000000000ll) continue;   // the counter is off
        long hi = -1000000;
        for (int i = 0; i < nz; i++) { FILE *f = fopen(zones[i], "r"); long v; if (f) { if (fscanf(f, "%ld", &v) == 1) { if (v > 1000) v /= 1000; if (v > hi && v < 200) hi = v; } fclose(f); } }   // millidegrees on most kernels
        if (nz) atomic_store(&g_temp_soc, hi > -1000000 ? (int)hi : -1000);
        if (filter && mReg && mInt) {
            jobject in = (*E)->CallObjectMethod(E, g_host.activity, mReg, NULL, filter); jstring k = (*E)->NewStringUTF(E, "temperature");
            jint t = in && k && !jx(E) ? (*E)->CallIntMethod(E, in, mInt, k, -10000) : -10000; if (jx(E)) t = -10000;
            atomic_store(&g_temp_bat, t > -10000 ? (t + 5) / 10 : -1000);
            { jstring kv = (*E)->NewStringUTF(E, "voltage"); jint vv = in && kv && !jx(E) ? (*E)->CallIntMethod(E, in, mInt, kv, -1) : -1; if (jx(E)) vv = -1; if (kv) (*E)->DeleteLocalRef(E, kv); if (vv > 0) atomic_store(&g_volt_mv, vv); }
            if (in) (*E)->DeleteLocalRef(E, in); if (k) (*E)->DeleteLocalRef(E, k);
        }
        {   // power: battery current x voltage. sysfs first; if the app may not read it, the BatteryManager's current_now (property 2) x the intent's voltage
            static int pw_n = 0; long cur = 0, vol = 0; int e1 = sys_long("/sys/class/power_supply/battery/current_now", &cur), e2 = sys_long("/sys/class/power_supply/battery/voltage_now", &vol), via = 0;
            if (e1 || e2) { int mv = atomic_load(&g_volt_mv); jint c = 0; if (bm && mProp) { c = (*E)->CallIntMethod(E, bm, mProp, 2); if (jx(E)) c = 0; }
                if (c != 0 && mv > 0) { cur = (long)c; vol = (long)mv * 1000; e1 = e2 = 0; via = 1; } }
            if (!e1 && !e2) { double c = (double)(cur < 0 ? -cur : cur), v = (double)vol; if (c < 100000) c *= 1000; if (v < 100000) v *= 1000; double w = c * v / 1e12; atomic_store(&g_watt_x100, (int)(w * 100 + 0.5));
                if (pw_n++ % 5 == 0) LOG("[perf] power %.2f W (current %ld, voltage %ld, %s)", w, cur, vol, via ? "BatteryManager" : "sysfs"); }
            else { atomic_store(&g_watt_x100, -1); if (pw_n++ % 30 == 0) LOG("[perf] power not readable (sysfs error %d/%d, BatteryManager %s, voltage %d mV)", e1, e2, bm ? "yes" : "no", atomic_load(&g_volt_mv)); }
        }
    }
    return NULL;
}

// ---- the pause menu: the game is held while it is open; touches and a controller's keys go to it. Two tabs (overlay_layout.h OVM_TAB_ITEMS): the gamepad's
// settings (shown, opacity, the layout editor, rumble, a controller's face buttons) and the game's (the frame rate counter, the mode, exporting and importing the save);
// Resume under them ----
static _Atomic int g_menu_hi = -1, g_menu_tab;   // the highlighted row (a controller's selection, or the row a finger is on), -1 none; the open tab
static _Atomic int g_menu_scroll;
int dm_menu_scroll_position(void) { return atomic_load(&g_menu_scroll); }
static _Atomic int g_menu_exit_armed;   // Exit game asked once (the bottom row's left half): the draw shows "Exit game?" and the next press on it ends the game
int dm_menu_exit_armed(void) { return atomic_load(&g_menu_exit_armed); }
static int g_menu_ptr = -1, g_menu_row = -2, g_menu_choice = -1;
static float g_menu_down_y; static int g_menu_down_scroll, g_menu_scrolled, g_menu_can_scroll;
static _Atomic int g_tx_ver;   // the text entry's edit count: the panel is drawn again when it changes
static _Atomic int g_ed_st;    // the layout editor's state for dm_menu_state (overlay_layout.h OVE_ST)
static _Atomic int g_sp_on, g_sp_hi = -1, g_sp_ver;   // the save picker (below): open, its highlighted row, its edit count
static _Atomic int g_sv_st;                           // Export save: its outcome (overlay_layout.h OVX_*); the export count no longer feeds dm_menu_state (bit 24 is the tab's third bit), the change toggle redraws the row
// (c3riga1) the user: with the menu open the change could not be seen. As a row that changes what is on the screen is used, the rest of the menu goes and the row stays where it is, over the
// picture with our keys and HUD as they are now; a touch anywhere else brings the menu back. DM_C3_SOLO=0: as before
static _Atomic int g_solo;   // its item + 1
int dm_c3_solo(void); int dm_c3_solo(void) { return atomic_load(&g_menu) && !atomic_load(&g_edit) && !atomic_load(&g_sp_on) && !atomic_load(&g_tx_on) ? atomic_load(&g_solo) : 0; }   // gfx_vk_present.c
static void solo_enter(int item) {
    if (atomic_load(&g_solo) == item + 1 || !dm_is_c3() || dm_ui_zh() || dm_external_active() || dm_overlay_visible() != 1 || envoff("DM_C3_SOLO") || ((item == OVM_C3_HSTYLE || item == OVM_C3_HUDPOS || item == OVM_C3_ACT) && dm_c3_ctx_mask() != ~0u)) return;   // (the HUD is not drawn over the game's menus)
    atomic_store(&g_solo, item + 1); static int n; if (n++ < 60) LOG("[menu] only the row %d is left, to see what it does", item);
}
static void *solo_pulse_run(void *a) {
    (void)a;
    for (;;) {
        while (now_ns() < atomic_load(&g_pulse_end) && atomic_load(&g_menu)) usleep(10000);
        atomic_store(&g_pulse, 0); hold_sync(); dm_overlay_redraw();
        if (now_ns() >= atomic_load(&g_pulse_end) || !atomic_load(&g_menu) || atomic_exchange(&g_pulse, 1)) return NULL;
        hold_sync();   // (asked again as it ended)
    }
}
static void solo_pulse(void) {   // the game's own weapon box shows or goes only in a new frame of the game: it goes on for a third of a second, no key pressed, and is held again
    atomic_store(&g_pulse_end, now_ns() + 350000000ull); if (atomic_exchange(&g_pulse, 1)) return;
    pthread_t t; if (pthread_create(&t, NULL, solo_pulse_run, NULL)) { atomic_store(&g_pulse, 0); return; }
    pthread_detach(t); hold_sync(); static int n; if (n++ < 60) LOG("[menu] the game goes on for a moment, to show its HUD");
}
int dm_menu_sel(void);
int dm_menu_sel(void) { return atomic_load(&g_menu_hi); }
int dm_menu_state(void) {
    if (atomic_load(&g_tx_on)) return OVT_ST | (atomic_load(&g_tx_ver) & 0xffff);   // the text entry's panel (gfx_vk_present.c ov_text_panel)
    if (!atomic_load(&g_menu)) return -1;
    if (atomic_load(&g_edit)) return OVE_ST | atomic_load(&g_ed_st);
    if (atomic_load(&g_sp_on)) return OVS_ST | (atomic_load(&g_sp_hi) + 1) << 4 | (atomic_load(&g_sp_ver) & 255) << 20;
    int lossless = vk_lsfg_available(), hi = atomic_load(&g_menu_hi);   // 16 rows and "none" are 17 values in four bits: the last row (Resume) is packed as none with the toggle bit turned, the draw asks dm_menu_sel
    return atomic_load(&g_set_overlay) | atomic_load(&g_set_rumble) << 1 | (dm_opmode() != 0) << 2 | atomic_load(&g_set_fps) << 3 | (hi + 1 & 15) << 4 |
           (atomic_load(&g_menu_tab) & 1) << 8 | (atomic_load(&g_menu_tab) >> 1 & 1) << 19 |
           (atomic_load(&g_set_opacity) - OV_OPACITY_MIN) / 5 << 9 | (atomic_load(&g_set_sharp) / 25) << 13 |
           (atomic_load(&g_sv_st) & 7) << 20 | ((atomic_load(&g_menu_tab) >> 2 & 1) << OVM_TAB_BIT2) | pad_labels() << 28 | atomic_load(&g_set_sr) << 23 |
           (lossless && atomic_load(&g_set_framegen)) << OVM_FRAMEGEN_BIT | lossless << OVM_FG_AVAILABLE_BIT |
           (dm_framegen_target() == 0) << OVM_FG_UNCAPPED_BIT |
           atomic_load(&g_menu_exit_armed) << 29 | ((atomic_load(&g_fps_ver) ^ (hi >= 15)) & 1) << 30;
           // The change counter is one toggle bit: two changes inside one raster interval (~33 ms) cancel out and the panel
           // shows the older value until the next change — accepted, a human press pair is slower than that. The Exit game's
           // armed state needs a bit of its own in dm_menu_state, or the panel's cache key does not change and "Exit game?" is not drawn.
}
int dm_ui_zh(void) {
    const char *e = getenv("DM_UI_LANG");
    if (e && *e) return e[0] == 'z' || e[0] == 'Z';
    static _Atomic int sys = -1;
    int cur = atomic_load(&sys);
    if (cur >= 0) return cur;
    char loc[PROP_VALUE_MAX] = "";
    if (!__system_property_get("persist.sys.locale", loc) || !loc[0])
        if (!__system_property_get("ro.product.locale", loc) || !loc[0])
            __system_property_get("persist.sys.language", loc);
    cur = (loc[0] == 'z' || loc[0] == 'Z') && (loc[1] == 'h' || loc[1] == 'H');
    atomic_store(&sys, cur);
    return cur;
}
int dm_ui_it(void) {   // nx2arm-c3: the player's choice (the Game tab's Language row); DM_UI_LANG=it forces it
    const char *e = getenv("DM_UI_LANG");
    if (e && *e) return (e[0] == 'i' || e[0] == 'I') && (e[1] == 't' || e[1] == 'T');
    return atomic_load(&g_ui_it);
}
JNIEXPORT jboolean JNICALL Java_org_nx2a_GameFiles_isChinese(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return dm_ui_zh() ? JNI_TRUE : JNI_FALSE;
}
// gfx_vk_present.c draws the counter: not while the menu holds the game, except under the pause menu's Counter and Style tabs, where it shows what they change
int dm_overlay_fps(void) { return atomic_load(&g_menu) ? atomic_load(&g_menu_tab) >= 3 && !atomic_load(&g_edit) && !atomic_load(&g_sp_on) && !atomic_load(&g_tx_on) : atomic_load(&g_set_fps); }
int dm_overlay_sr(void) { return atomic_load(&g_set_sr); }   // gfx_vk_present.c: the present pass upscales with SGSR 1.0 when the picture grows
int dm_overlay_stretch(void) { return g_c3_exported && dm_is_c3() ? !dm_c3_aspect() : atomic_load(&g_set_stretch); }   // (c3forma1) the exported Crysis 3: 20:9 fills, the other shapes have their box   // gfx_vk_present.c: the present fills the whole window, aspect ignored
int dm_overlay_sharp(void) { return atomic_load(&g_set_sharp); }   // its Sharpness, percent
static void menu_open(int hi) {
    if (!atomic_load(&g_running) || atomic_exchange(&g_menu, 1)) return;
    { void dm_c3_ctx_freeze(int); dm_c3_ctx_freeze(1); }   // (patch-c3ctx3) the pad of the moment stays (and is the one the editor changes)
    if (atomic_load(&g_c3_wm)) c3_wm_set(0);   // (patch-c3wm3) MENU ARMA lets − go: the game closes its weapon menu when it goes on, so the menu does not leave it open
    // (06/12: the editor opened from the weapon menu, saved, and back in the game the weapon menu was still open, − still held, the pad still the weapon menu's)
    atomic_store(&g_solo, 0); atomic_store(&g_menu_hi, hi); atomic_store(&g_menu_scroll, 0); g_menu_ptr = -1;
    if (atomic_load(&g_sv_st) != OVX_BUSY) atomic_store(&g_sv_st, OVX_IDLE);   // the last export's note goes (one still copying stays)
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); atomic_store(&g_touch_btn, 0);   // nothing stays pressed in the game
    for (int i = 0; i < 16; i++) atomic_store(&g_press_t[i], 0);
    for (int s = 0; s < 2; s++) { atomic_store(&g_stick_t[s], 0); for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], 0); }
    stick_at_clear();
    if (g_pad_used) { pthread_mutex_lock(&g_slot_mu); for (int p = 0; p < DM_PLAYERS; p++) { g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]); pad_publish(p); } pthread_mutex_unlock(&g_slot_mu); }
    for (int i = 0; i < 32; i++) g_ptr_ctl[i] = 0;
    dm_haptics_suspend(4, 1);   // (bits 1 and 2 are the iOS front end's reasons)
    hold_sync(); dm_overlay_redraw();
    LOG("[menu] opened: the game is paused");
}
static void ed_cancel(void); static void sp_back(void);
static void menu_close(void) {
    if (atomic_load(&g_edit)) { ed_cancel(); return; }   // the editor first: its changes are kept or thrown away before the game goes on
    if (atomic_load(&g_sp_on)) { sp_back(); return; }    // the save picker: back a step
    if (!atomic_exchange(&g_menu, 0)) return;
    { void dm_c3_ctx_freeze(int); dm_c3_ctx_freeze(0); }   // (patch-c3ctx3)
    g_menu_ptr = -1; atomic_store(&g_menu_t, 0); atomic_store(&g_solo, 0);
    atomic_store(&g_menu_exit_armed, 0);   // an armed Exit game goes back to plain when the menu closes any other way (a touch outside, Back, +)
    hold_sync(); dm_haptics_suspend(4, 0); dm_overlay_redraw();
    LOG("[menu] closed: the game goes on (gamepad %s, opacity %d%%, sticks %s, rumble %s, face buttons by %s, frame rate %s %#x, super resolution %s (%d%% sharp), %s)", atomic_load(&g_set_overlay) ? "on" : "off", atomic_load(&g_set_opacity),
        atomic_load(&g_set_zone) ? "half screen" : "circle",
        atomic_load(&g_set_rumble) ? "on" : "off", pad_labels() ? "label" : "position", atomic_load(&g_set_fps) ? "shown" : "hidden", atomic_load(&g_fps_opts), atomic_load(&g_set_sr) ? "on" : "off",
        atomic_load(&g_set_sharp), dm_opmode() ? "docked" : "handheld");
}
static void menu_sharp(int v) {   // the Sharpness slider: whole 25 percent steps, drawn at once and saved when the finger lifts or with each controller step
    v = v < 0 ? 0 : v > 100 ? 100 : (v + 12) / 25 * 25;
    if (atomic_exchange(&g_set_sharp, v) != v) { dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_opacity(int v) {   // the slider: a new value is drawn at once and saved when the finger lifts (menu_touch) or with each controller step
    v = v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v;
    if (atomic_exchange(&g_set_opacity, v) != v) { solo_enter(OVM_OPACITY); dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_run(int v) {   // (c3corsa1) the Run distance slider: five steps (1, 1.5, 2, 2.5, 3), live (the change count draws the panel again, as for the other rows with no bit of their own)
    v = v < OV_C3_RUN_MIN ? OV_C3_RUN_MIN : v > OV_C3_RUN_MAX ? OV_C3_RUN_MAX : (v + 25) / 50 * 50;
    if (dm_c3_run_pct() != v) { atomic_store(&g_c3runp, v); atomic_fetch_add(&g_fps_ver, 1); dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static int menu_run_at(float x, const float p[4], float slot) { float t[3]; ov_menu_track(p, slot, t); if (x < t[0] - t[2] * 0.08f) return dm_c3_run_pct();   // on the row's name: nothing changes
    return OV_C3_RUN_MIN + ov_menu_track_pct(x, p, slot) * (OV_C3_RUN_MAX - OV_C3_RUN_MIN) / 100; }
static int menu_is_sens(int item) { return ov_c3_sens_no(item) >= 0; }
static void menu_sens(int item, int v) {   // the two look sliders, live
    int k = ov_c3_sens_no(item); v = c3_sens_fit(v);
    if (atomic_exchange(&g_c3sens[k], v) != v) { atomic_fetch_add(&g_fps_ver, 1); dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static int menu_sens_at(int item, float x, const float p[4], float slot) { float t[3]; ov_menu_track(p, slot, t); if (x < t[0] - t[2] * 0.08f) return dm_c3_sens(ov_c3_sens_no(item));   // on the row's name: nothing changes
    return OV_C3_SENS_MIN + ov_menu_track_pct(x, p, slot) * (OV_C3_SENS_MAX - OV_C3_SENS_MIN) / 100; }
static void menu_tab(int t) { int n = ovm_tabs(); t = (t % n + n) % n; if (atomic_exchange(&g_menu_tab, t) != t) { atomic_store(&g_menu_scroll, 0); dm_haptics_android_tap(); } dm_overlay_redraw(); }
static void menu_set_fg_choice(int choice) {
    if (choice < 0) return;
    int target = choice ? 0 : 60;
    if (atomic_exchange(&g_set_fg_target, target) != target) {
        settings_save();
        dm_haptics_android_tap();
    }
    dm_overlay_redraw();
}
static void ed_open(void); static void sp_open(void); static void save_export(void);
static void menu_audio(void) {
    if (!g_host.vm || !g_host.activity || !g_audio_menu_method) return;
    JNIEnv *e = NULL; int attached = 0;
    if ((*g_host.vm)->GetEnv(g_host.vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_host.vm)->AttachCurrentThread(g_host.vm, &e, NULL) != JNI_OK) return;
        attached = 1;
    }
    (*e)->CallVoidMethod(e, g_host.activity, g_audio_menu_method);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); LOG("[menu] audio selection is unavailable"); }
    if (attached) (*g_host.vm)->DetachCurrentThread(g_host.vm);
}
// Exit game (the pause menu's bottom row's left half): the activity finishes the way Android ends it — Activity.finish()
// through JNI, never a hard exit: the game may be mid-write, and its saves commit atomically (#463). The menu runs
// on the input thread, so attach like menu_audio; a resume before the destroy finishes again (g_quit, on_resume).
// Exit game (the pause menu's bottom row's left half): the App shell's exitGame ends the page and the process the way the app's own buttons do
// (GameActivity.endProcess — one game per process; a bare finish() leaves the host running, a ghost with no page). The standalone shell finishes
// its NativeActivity instead; a resume before the destroy finishes again (g_quit, on_resume). The menu runs on the input thread: attach like
// menu_audio. Only when no finish is possible does the process end itself.
static void menu_exit(void) {
    if (!g_host.vm || (!g_host.activity && !g_na_act)) { LOG("[RED] [menu] no activity to finish: the process ends itself"); _exit(0); }
    JNIEnv *e = NULL; int attached = 0;
    if ((*g_host.vm)->GetEnv(g_host.vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_host.vm)->AttachCurrentThread(g_host.vm, &e, NULL) != JNI_OK) { LOG("[RED] [menu] cannot attach for the exit: the process ends itself"); _exit(0); }
        attached = 1;
    }
    if (g_host.activity && g_exit_method) {
        (*e)->CallVoidMethod(e, g_host.activity, g_exit_method);
        if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); LOG("[RED] [menu] exitGame failed: the process ends itself"); _exit(0); }
    } else {
        jclass c = (*e)->GetObjectClass(e, g_na_act->clazz); jmethodID m = c ? (*e)->GetMethodID(e, c, "finish", "()V") : NULL;
        if (m) (*e)->CallVoidMethod(e, g_na_act->clazz, m);
        if (!m || (*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); LOG("[RED] [menu] Activity.finish() failed: the process ends itself"); _exit(0); }
        atomic_store(&g_quit, 1);
    }
    if (attached) (*g_host.vm)->DetachCurrentThread(g_host.vm);
    LOG("[menu] exit game: the activity finishes");   // only the ways through are logged: every failure above ended the process with a [RED] line
}
static void menu_lossless_import(void) {
    if (!g_host.vm || !g_host.activity || !g_lossless_import_method) return;
    JNIEnv *e = NULL; int attached = 0;
    if ((*g_host.vm)->GetEnv(g_host.vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_host.vm)->AttachCurrentThread(g_host.vm, &e, NULL) != JNI_OK) return;
        attached = 1;
    }
    (*e)->CallVoidMethod(e, g_host.activity, g_lossless_import_method);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); LOG("[menu] Lossless.dll import is unavailable"); }
    if (attached) (*g_host.vm)->DetachCurrentThread(g_host.vm);
}
int dm_menu_row_off(int item) {   // (c3menu18) a Crysis 3 row that counts only with another one: grey, its presses do nothing. Bow: the aim switch on; the minimap's size: the minimap high
    if (!dm_is_c3()) return 0;
    if (item == OVM_C3_BOW) { (void)dm_c3_sw(C3SW_ZL); return !(atomic_load(&g_c3sw) >> C3SW_ZL & 1); }   // (the row's own state: a controller switches the helper off, not the row)
    if (item == OVM_C3_SENSG || item == OVM_C3_SENSGA) return !atomic_load(&g_motion_on);   // the user: with the gyroscope off its speed is not to be set
    return item == OVM_C3_HUDSZ && atomic_load(&g_c3hpos) == 1;
}
static void menu_do(int item) {
    if (dm_menu_row_off(item)) return;
    if (item != OVM_EXIT) atomic_store(&g_menu_exit_armed, 0);   // any other row's press takes an armed Exit game back to plain
    if (item == OVM_OVERLAY) { atomic_store(&g_set_overlay, !atomic_load(&g_set_overlay)); atomic_store(&g_overlay, 1); settings_save(); }
    else if (item == OVM_RUMBLE) { int on = !atomic_load(&g_set_rumble); atomic_store(&g_set_rumble, on); dm_haptics_android_set(on); settings_save(); }
    else if (item == OVM_FPS) {   // nx2arm-c3: one switch for the counter: on brings its FPS, temperature and battery/watt rows with it
        int on = !atomic_load(&g_set_fps); atomic_store(&g_set_fps, on);
        if (on) { int o = atomic_load(&g_fps_opts); atomic_store(&g_fps_opts, fpso_pack(fpso_rows(o) | FPSO_FPS | FPSO_SOC | FPSO_BAT, fpso_pos(o), fpso_colour(o), fpso_outline(o), fpso_size(o))); atomic_fetch_add(&g_fps_ver, 1); }
        settings_save();
    }
    else if (fps_opt_press(item)) settings_save();   // the counter's rows, corner, colour, outline and size
    else if (item == OVM_FRAMEGEN) {
        if (!vk_lsfg_available()) { dm_overlay_redraw(); return; }
        atomic_fetch_xor(&g_set_framegen, 1);
        settings_save();
    }
    else if (item == OVM_FG_TARGET) { menu_set_fg_choice(dm_framegen_target() == 60); return; }
    else if (item == OVM_SR) { atomic_store(&g_set_sr, !atomic_load(&g_set_sr)); settings_save(); }   // the next present draws the frame again through it
    else if (item == OVM_STRETCH) { atomic_store(&g_set_stretch, !atomic_load(&g_set_stretch)); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // (no bit of dm_menu_state is free: the change count draws the panel again) the next present fills the window (or fits it again)
    else if (item == OVM_SHARP) return;   // (the slider is dragged, or stepped with left and right, as the opacity's)
    else if (item == OVM_MODE) { dm_set_opmode(dm_opmode() ? 0 : 1); settings_save(); }   // the game takes it when it goes on
    else if (item == OVM_PAD) { atomic_store(&g_set_labels, !pad_labels()); settings_save(); }   // at once (pad_labels)
    else if (item == OVM_ZONE) { atomic_store(&g_set_zone, !atomic_load(&g_set_zone)); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // (no bit of dm_menu_state is free: the change count draws the panel again)
    else if (item == OVM_TAB) { menu_tab(atomic_load(&g_menu_tab) + 1); return; }
    else if (item == OVM_EDIT) { dm_haptics_android_tap(); ed_open(); return; }
    else if (item == OVM_OPACITY || item == OVM_C3_RUN || menu_is_sens(item)) return;   // (the slider is dragged, or stepped with left and right)
    else if (item == OVM_EXPORT) { if (atomic_load(&g_sv_st) == OVX_BUSY) return; save_export(); }
    else if (item == OVM_IMPORT) { dm_haptics_android_tap(); sp_open(); return; }
    else if (item == OVM_AUDIO) { menu_audio(); }
    else if (item == OVM_PIN) {   // the PROFILE row: 30 -> 40 -> 60 -> 60 Low -> 30. 40 and 60 pin the frame step, Low adds the engine's dynamic resolution (DM_DYN_SCALE=high); 30 keeps the full quality set, the others the low one (a restart)
        const char *pe = getenv("DM_FPS_PIN"), *de = getenv("DM_DYN_SCALE"); int pin = pe ? atoi(pe) : 0, dyn = de && de[0] && strcmp(de, "0") != 0;
        int cur = pin == 40 ? 1 : pin == 60 ? 2 : 0, nx = (cur + 1) % 3; (void)dyn;   // nx2arm-c3: 30 -> 40 -> 60 -> 30, never Low (it broke the sky)
        int pn = nx == 0 ? 30 : nx == 1 ? 40 : 60, tgt = nx == 0 ? 30 : 60;
        atomic_store(&g_set_fps_tgt, tgt); setenv("DM_FPS_TARGET", tgt == 60 ? "60" : "30", 1);
        atomic_store(&g_set_fps_pin, pn); setenv("DM_FPS_PIN", pn == 60 ? "60" : pn == 40 ? "40" : "30", 1);
        unsetenv("DM_DYN_SCALE");
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_OC) {   // the GPU's turbo clock, off -> on (DM_GPU_TURBO, live; auto and need stay env.txt's)
        int on = !atomic_load(&g_set_gpu_turbo); atomic_store(&g_set_gpu_turbo, on);
        if (on) setenv("DM_GPU_TURBO", "1", 1); else unsetenv("DM_GPU_TURBO");
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item >= OVM_T_ASYNC && item <= OVM_T_QVP) {   // nx2arm-c3: a Tests row: the env switch flips now (live for the pipelines and the order), kept for the next start
        int k = item - OVM_T_ASYNC; const char *e = getenv(OVM_T_ENV[k]); int on = e ? atoi(e) != 0 : OVM_T_DEF[k];
        setenv(OVM_T_ENV[k], on ? "0" : "1", 1); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_USE) {   // nx2arm-c3: the USE button: pop-up -> fixed hand -> white circle -> pop-up
        (void)dm_c3_sw(0); int m = atomic_load(&g_c3sw), fx = m >> C3SW_USEFIX & 1, rg = m >> C3SW_USERING & 1, ky = m >> C3SW_USEKEY & 1;
        int mode = !fx ? 0 : ky ? 3 : rg ? 2 : 1; mode = mode ? 0 : 1;   // (c3use2026-12-18) pop-up <-> fixed only
        fx = mode != 0; rg = mode == 2; ky = mode == 3;
        m = (m & ~(1 << C3SW_USEFIX | 1 << C3SW_USERING | 1 << C3SW_USEKEY)) | fx << C3SW_USEFIX | rg << C3SW_USERING | ky << C3SW_USEKEY; atomic_store(&g_c3sw, m); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_JCS) {   // (c3jcs1) Jump / crouch swipe ON <-> OFF, live: ON = the jump key with its arrows and no separate crouch key; OFF = a plain jump key and the crouch key
        (void)dm_c3_sw(0); { int m = atomic_load(&g_c3sw), nx = m >> C3SW_JCOFF & 1 ? 1 : m >> C3SW_JCTS & 1 ? 0 : 2;   // (c3menu23) two keys -> one key, the arrows -> one key, the swipe look -> two keys
          m &= ~(1 << C3SW_JCOFF | 1 << C3SW_JCTS); if (nx == 0) m |= 1 << C3SW_JCOFF; else if (nx == 2) m |= 1 << C3SW_JCTS; atomic_store(&g_c3sw, m); }
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_SLOW) {   // nx2arm-c3: off -> light -> medium -> strong -> off, live (the switch bit follows: on unless off)
        int l = (atomic_load(&g_c3slow) + 1) % 4; atomic_store(&g_c3slow, l); (void)dm_c3_sw(0);
        if (l) atomic_fetch_or(&g_c3sw, 1 << C3SW_SLOW); else atomic_fetch_and(&g_c3sw, ~(1 << C3SW_SLOW));
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_HSTYLE) {
        int was = atomic_load(&g_c3hudo), v = (dm_c3_hudrow() + 1) % 4; atomic_store(&g_c3hudo, v == 3); if (v < 3) atomic_store(&g_c3hst, v == 2 ? 3 : v);
        solo_enter(OVM_C3_HSTYLE); if (was != (v == 3) && dm_c3_solo() && dm_c3_hudlive()) solo_pulse();   // (c3riga1)
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_ACT || item == OVM_C3_TABST || item == OVM_C3_AMMO || item == OVM_C3_CTL || item == OVM_C3_CLOAKST) {   // nx2arm-c3 (c3menu1): the style rows, live
        _Atomic int *a = item == OVM_C3_ACT ? &g_c3act : item == OVM_C3_TABST ? &g_c3tabst : item == OVM_C3_AMMO ? &g_c3ammo : item == OVM_C3_CLOAKST ? &g_c3clk : &g_c3ctl;
        int n = item == OVM_C3_CTL || item == OVM_C3_CLOAKST ? 3 : 2; (void)dm_c3_cloakst();
        (void)dm_c3_act(); (void)dm_c3_top(); (void)dm_c3_ammo_on(); if (atomic_load(&g_c3ctl) < 0) atomic_store(&g_c3ctl, 0);
        if (item == OVM_C3_CLOAKST) atomic_store(a, atomic_load(a) == 0 || atomic_load(a) == 1 ? 2 : 0);   // (c3clk2) the cloak key: the eye (0) or the classic icon (2), no circle
        else atomic_store(a, (atomic_load(a) + 1) % n);
        if (item == OVM_C3_CTL) atomic_store(&g_overlay, !dm_c3_ctl_on());   // the touch gamepad goes with a controller, back without
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
        if (item == OVM_C3_ACT) solo_enter(item);   // (c3riga3) our keys: the game stays still
    }
    else if (item == OVM_C3_HUDSZ || item == OVM_C3_HUDPOS) {   // nx2arm-c3 (c3hud1): the minimap's size (no row) and place, one value on with each press, live
        _Atomic int *a = item == OVM_C3_HUDSZ ? &g_c3hsz : &g_c3hpos; int n = item == OVM_C3_HUDSZ ? 4 : 2;
        atomic_store(a, (atomic_load(a) + 1) % n);
        atomic_fetch_add(&g_fps_ver, 1); settings_save();
        if (item == OVM_C3_HUDPOS) { solo_enter(item); if (dm_c3_solo()) solo_pulse(); }   // (c3riga2) the game draws the minimap, and the visor key goes with it
    }
    else if (item == OVM_C3_ARR) { atomic_store(&g_c3arr, !atomic_load(&g_c3arr)); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // (c3scelta1) live
    else if (item == OVM_C3_HINTS || item == OVM_C3_SKP) {   // (c3hints1) from the next start; (c3silpop1) live
        _Atomic int *a = item == OVM_C3_HINTS ? &g_c3hints : &g_c3silpop; atomic_store(a, !atomic_load(a)); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_ICO) {   // (c3styles1) Icons: colour <-> green, kept for the next start (the images are read once, at the game's start)
        atomic_store(&g_c3ico, (atomic_load(&g_c3ico) + 1) % 2); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_SHAPE) { atomic_store(&g_c3shape, (dm_c3_shape_saved() + 1) % 4); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // (c3forma1) from the next start
    else if (item == OVM_C3_KD) {   // (c3kill3) the silent kill: the next choice, from the next start
        int v = (dm_c3_kill_saved() + 1) % 3; atomic_store(&g_c3kd, v != 0); atomic_store(&g_c3ka, v ? v + 1 : 0); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_C3_HAND) {   // nx2arm-c3 (beta): one hand for every action, live
        (void)dm_c3_sw(0); atomic_fetch_xor(&g_c3sw, 1 << C3SW_HAND); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item >= OVM_C3_AA && item <= OVM_C3_RING) {   // nx2arm-c3: a Crysis switch, at once
        int b = item - OVM_C3_AA; (void)dm_c3_sw(0); atomic_fetch_xor(&g_c3sw, 1 << b); atomic_fetch_add(&g_fps_ver, 1); settings_save();
    }
    else if (item == OVM_HAPT) {   // nx2arm-c3: the touch feedback on / off, at once (one tap when it goes on)
        int on = !atomic_load(&g_hapt); atomic_store(&g_hapt, on); dm_haptics_android_tap_on(on);
        atomic_fetch_add(&g_fps_ver, 1); settings_save(); if (on) dm_haptics_android_tap(); dm_overlay_redraw(); return;
    }
    else if (item == OVM_LANG) { atomic_store(&g_ui_it, !atomic_load(&g_ui_it)); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // nx2arm-c3: English <-> Italiano, at once
    else if (item == OVM_DYN) {   // nx2arm-c3: the host's dynamic resolution, off -> medium (live: hle_nvn.c reads DM_DYN_SCALE every frame); not kept, every game starts with it off
        const char *e = getenv("DM_DYN_SCALE");
        if (e && e[0] && strcmp(e, "0") != 0) { unsetenv("DM_DYN_SCALE"); unsetenv("DM_DYN_FPS"); }
        else { int pin = atomic_load(&g_set_fps_pin); setenv("DM_DYN_FPS", pin == 60 ? "60" : "30", 1); setenv("DM_DYN_SCALE", "medium", 1); }   // the budget is a share of the frame rate played (30 for the 30 and 40 profiles: 60's 14 ms budget halved the picture at 30 fps)
        atomic_fetch_add(&g_fps_ver, 1);
    }
    else if (item == OVM_MOTION) { motion_set(!atomic_load(&g_motion_on)); settings_save(); }   // the device's gyroscope moves player 1's six-axis sensor (live; motion_set)
    else if (item == OVM_EXIT) {   // two presses: the first arms ("Exit game?"), the second ends the game (menu_exit)
        if (atomic_exchange(&g_menu_exit_armed, 1)) menu_exit();
        dm_haptics_android_tap(); dm_overlay_redraw(); return;
    }
    else if (item == OVM_FG_IMPORT) { menu_lossless_import(); }
    if (item >= 0 && item < OVM_N) dm_haptics_android_tap();
    if (item == OVM_RESUME) menu_close(); else dm_overlay_redraw();
}
// ---- 裸数据输入面（front_input.h）：核心吃的东西 ----
// 每个壳（本文件底部的 NativeActivity 路径、App 的 JNI 适配层、将来别的平台的前端）把平台自己的事件对象
// 转成这份数据再交给核心；核心不做任何平台调用。action 已按 MASK 掩码、action_pointer 已移位；
// BRAKE/GAS 由壳折算进 LTRIGGER/RTRIGGER（axis[4]/axis[5]）。
struct dm_front_input {
    int32_t source, device;
    int32_t action, action_pointer;
    int32_t pointers;
    dm_front_pointer p[16];
    float axis[8];
};

static void menu_step(int item, int back) {   // (c3menu7) a row's value: the next, or the one before (every step but one)
    int n = back ? dm_ov_choices(item) - 1 : 1; do menu_do(item); while (--n > 0);
}
// the user: the menu was hard to scroll: most rows on the screen are sliders, and a finger on one only moved its value. Now the finger's first move decides: up or down scrolls, from any row and from
// the space between two groups; sideways moves the slider; a tap on the slider's line sets it there as the finger lifts
static float g_menu_down_x; static int g_menu_slide, g_menu_gap;   // g_menu_slide: -1 the row has no slider, 0 not decided yet, 1 the finger moves it
static int menu_slider(int item) { return item == OVM_OPACITY || item == OVM_SHARP || item == OVM_C3_RUN || menu_is_sens(item); }
static void menu_slide_to(int item, float x, const float p[4], float slot) {
    if (dm_menu_row_off(item)) return;
    float t[3]; ov_menu_track(p, slot, t); if (g_menu_down_x < t[0] - t[2] * 0.08f) return;   // the finger went down on the row's name: nothing changes
    if (item == OVM_OPACITY) menu_opacity(ov_menu_track_value(x, p, slot)); else if (item == OVM_SHARP) menu_sharp(ov_menu_track_pct(x, p, slot));
    else if (item == OVM_C3_RUN) menu_run(menu_run_at(x, p, slot)); else if (menu_is_sens(item)) menu_sens(item, menu_sens_at(item, x, p, slot));
}
static void menu_touch(const struct dm_front_input *in, float W, float H) {   // a press on a row does it when it lifts there; a tap outside the panel or on the menu button closes
    int act = in->action, ai = in->action_pointer;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = in->p[i].id & 31;
    float x = in->p[i].x, y = in->p[i].y, p[4], vr[4]; ov_menu_rect(W, H, p); ov_menu_rowrect(p, 0, vr);
    int tab = atomic_load(&g_menu_tab); float offset = ov_menu_scroll_rows(atomic_load(&g_menu_scroll));
    int c = ctl_at(x, y, W, H), inpanel = x >= p[0] && x <= p[0] + p[2] && y >= p[1] && y <= p[1] + p[3];   // nx2arm-c3: inside the menu's panel the panel wins (the gear at the top in the middle sits over the middle tab)
    int row = (c >= 0 && OV_CTLS[c].kind == OV_MENU && !inpanel) || (dm_is_c3() && ov_c3_pill_at(OV_CTLS, W, H, x, y)) ? -3 : ov_menu_scroll_row_at(x, y, W, H, tab, offset);
    float slot = ov_menu_scroll_slot(tab, offset, row);
    int item = row >= 0 ? ov_menu_item(tab, row) : -1;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_menu_ptr >= 0) return;
        if (dm_c3_solo() && item != atomic_load(&g_solo) - 1) {   // (c3riga1) anywhere but on the row left: the menu is back, and this touch does nothing else
            atomic_store(&g_solo, 0); g_menu_ptr = id; g_menu_row = -9; g_menu_slide = -1; g_menu_gap = g_menu_scrolled = g_menu_can_scroll = 0; dm_haptics_android_tap(); dm_overlay_redraw(); return; }
        {   // an armed Exit game goes back to plain on a press anywhere but its own half of the bottom row (a tab, a slider, a scroll, another row)
            int on_exit = 0;
            if (item == OVM_RESUME) { float rr[4]; ov_menu_scroll_rowrect(p, tab, offset, row, rr); on_exit = x < rr[0] + rr[2] / 2; }
            if (!on_exit) atomic_store(&g_menu_exit_armed, 0);
        }
        g_menu_ptr = id; g_menu_row = row;
        g_menu_down_y = y; g_menu_down_scroll = atomic_load(&g_menu_scroll); g_menu_scrolled = 0;
        g_menu_down_x = x; g_menu_slide = menu_slider(item) ? 0 : -1; g_menu_gap = row == -1 && inpanel && y > vr[1] + vr[3] && y < vr[1] + vr[3] * (OVM_VIEW_ROWS - 1); if (g_menu_gap) g_menu_row = 1;
        g_menu_can_scroll = (g_menu_gap || (row > 0 && row < OVM_ROWS - 1)) && ov_menu_scroll_limit(tab) > 0 && !dm_c3_solo();
        g_menu_choice = ov_menu_fg_choice(item) ? ov_menu_fg_choice_at(x, p, slot) : -1;
        if (item == OVM_TAB) menu_tab(ov_menu_tab_at(x, p));   // a tab opens as the finger touches it
        if (row >= 0) { atomic_store(&g_menu_hi, item >= 0 ? row : -1); dm_overlay_redraw(); }
    } else if (act == AMOTION_EVENT_ACTION_MOVE && g_menu_ptr >= 0 && g_menu_row >= 0) {   // the slider follows the finger; another row's highlight follows it off the row and back
        for (int k = 0; k < in->pointers; k++) if ((in->p[k].id & 31) == g_menu_ptr) {
            float kx = in->p[k].x, ky = in->p[k].y;
            int down_item = ov_menu_item(tab, g_menu_row);
            float down_slot = ov_menu_scroll_slot(tab, offset, g_menu_row);
            if (!g_menu_gap && g_menu_slide == 0 && !g_menu_scrolled) {
                float ax = fabsf(kx - g_menu_down_x), ay = fabsf(ky - g_menu_down_y), slop = vr[3] * 0.18f;
                if (ax <= slop && ay <= slop) continue;
                if (ax >= ay || !g_menu_can_scroll) g_menu_slide = 1;
            }
            if (!g_menu_gap && g_menu_slide == 1) { menu_slide_to(down_item, kx, p, down_slot); continue; }
            if (g_menu_can_scroll && (g_menu_scrolled || fabsf(ky - g_menu_down_y) > vr[3] * 0.18f)) {
                if (!g_menu_scrolled) g_menu_down_y -= copysignf(vr[3] * 0.18f, g_menu_down_y - ky);   // no jump when the gesture first clears touch slop
                int value = ov_menu_scroll_drag(tab, g_menu_down_scroll, (g_menu_down_y - ky) / vr[3]);
                g_menu_scrolled = 1; int hi = atomic_exchange(&g_menu_hi, -1), was = atomic_exchange(&g_menu_scroll, value);
                if (was != value || hi >= 0) dm_overlay_redraw();
                continue;
            }
            if (g_menu_gap) continue;
            int r = ov_menu_scroll_row_at(kx, ky, W, H, tab, offset), hi = r == g_menu_row && ov_menu_item(tab, r) >= 0 ? r : -1;
            if (atomic_exchange(&g_menu_hi, hi) != hi) dm_overlay_redraw();
        }
    } else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && id == g_menu_ptr) {
        int down = g_menu_row; g_menu_ptr = -1; atomic_store(&g_menu_hi, -1);
        if (g_menu_scrolled) { atomic_store(&g_menu_scroll, ov_menu_scroll_drag(tab, g_menu_down_scroll, (g_menu_down_y - y) / vr[3])); dm_overlay_redraw(); return; }   // no snapping or activation on release
        if (g_menu_gap) { dm_overlay_redraw(); return; }
        if (down >= 0 && menu_slider(ov_menu_item(tab, down))) { if (g_menu_slide == 0) menu_slide_to(ov_menu_item(tab, down), x, p, ov_menu_scroll_slot(tab, offset, down)); settings_save(); dm_overlay_redraw(); }
        else if (row == down && ov_menu_fg_choice(item)) {
            int choice = ov_menu_fg_choice_at(x, p, slot);
            if (choice >= 0 && choice == g_menu_choice) menu_set_fg_choice(choice);
            else dm_overlay_redraw();
        }
        else if (row == down && item == OVM_RESUME) {   // the bottom row: Exit game on its left half, Resume on its right — split at the same midline the draw centres its labels on
            float rr[4]; ov_menu_scroll_rowrect(p, tab, offset, row, rr);
            menu_do(x < rr[0] + rr[2] / 2 ? OVM_EXIT : OVM_RESUME);
        }
        else if (row == down && item >= 0 && item != OVM_TAB) {   // (c3menu7) around the left arrow of a value (ov_c3_menu_panel) it goes back; anywhere else on the row, on
            float rr[4]; ov_menu_scroll_rowrect(p, tab, offset, row, rr); float e = rr[0] + rr[2]; menu_step(item, dm_is_c3() && !dm_ui_zh() && x >= e - rr[2] * (OV_C3_VAL_W + 0.04f) && x < e - rr[2] * OV_C3_VAL_W * 0.7f);
        }
        else if (row == down && (row == -2 || row == -3)) { dm_haptics_android_tap(); menu_close(); }
        else dm_overlay_redraw();
    } else if (act == AMOTION_EVENT_ACTION_CANCEL) { g_menu_ptr = -1; atomic_store(&g_menu_hi, -1); dm_overlay_redraw(); }
}
static void ed_key(uint64_t bit); static void sp_key(uint64_t bit);
static void menu_key(uint64_t bit) {   // a controller key pressed while the menu is open: up and down go through the rows, left and right change the tab or the
    atomic_store(&g_menu_exit_armed, 0);   // any key takes an armed Exit game back to plain (up/down/L/R never reach menu_do)
    if (atomic_load(&g_edit)) { ed_key(bit); return; }   // opacity on their rows, L and R change the tab anywhere, A does the row, B and + close
    if (atomic_load(&g_sp_on)) { sp_key(bit); return; }
    int hi = atomic_load(&g_menu_hi), tab = atomic_load(&g_menu_tab), item = hi >= 0 ? ov_menu_item(tab, hi) : -1;
    if (dm_c3_solo() && !(item == atomic_load(&g_solo) - 1 && (bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT || bit == DM_BTN_A))) { atomic_store(&g_solo, 0); dm_overlay_redraw(); return; }   // (c3riga1)
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1) : (hi + (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1)) % OVM_ROWS; if (ov_menu_item(tab, hi) >= 0) break; }
        atomic_store(&g_menu_hi, hi); atomic_store(&g_menu_scroll, (int)lroundf(ov_menu_scroll_reveal(tab, ov_menu_scroll_rows(atomic_load(&g_menu_scroll)), hi) * OVM_SCROLL_UNITS)); dm_overlay_redraw();
    } else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_OPACITY) { menu_opacity(atomic_load(&g_set_opacity) + (bit == DM_BTN_LEFT ? -5 : 5)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && ov_menu_fg_choice(item)) menu_set_fg_choice(bit == DM_BTN_RIGHT);
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_C3_RUN) { menu_run(dm_c3_run_pct() + (bit == DM_BTN_LEFT ? -50 : 50)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && menu_is_sens(item)) { if (dm_menu_row_off(item)) return; menu_sens(item, dm_c3_sens(ov_c3_sens_no(item)) + (bit == DM_BTN_LEFT ? -5 : 5)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_SHARP) { menu_sharp(atomic_load(&g_set_sharp) + (bit == DM_BTN_LEFT ? -25 : 25)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_TAB) menu_tab(tab + (bit == DM_BTN_LEFT ? -1 : 1));
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item >= 0 && dm_ov_choices(item)) menu_step(item, bit == DM_BTN_LEFT);
    else if (bit == DM_BTN_L || bit == DM_BTN_ZL || bit == DM_BTN_R || bit == DM_BTN_ZR) {
        menu_tab(tab + (bit == DM_BTN_L || bit == DM_BTN_ZL ? -1 : 1));
        int next = atomic_load(&g_menu_tab);
        if (hi > 0 && ov_menu_item(next, hi) < 0) atomic_store(&g_menu_hi, OVM_ROWS - 1);   // (the other tab has fewer rows)
        else atomic_store(&g_menu_scroll, (int)lroundf(ov_menu_scroll_reveal(next, 0, hi) * OVM_SCROLL_UNITS));
    }
    else if (bit == DM_BTN_A) menu_do(hi < 0 ? OVM_RESUME : item);
    else if (bit == DM_BTN_B || bit == DM_BTN_PLUS) menu_close();
}

// ---- the save manager (saves_android.c): Export save copies the game's committed save to the files folder's saves/ on a thread of its own (the row shows it
// copying, then the export's name); Import save opens the picker, in the menu's panel (overlay_layout.h OVS_*): the saves there newest first, a page of
// OVM_VIEW_ROWS - 2 (left and right, L and R page), Back. A save chosen asks first; the import then waits for the next start (the save is not touched while the
// game runs) and the app ends, as the panel says. A controller: up and down choose, A does, B goes back; a finger taps a row, or outside the panel to go back ----
#define SP_MAX 64
#define SP_PER (OVM_VIEW_ROWS - 2)
static pthread_mutex_t g_sp_mu = PTHREAD_MUTEX_INITIALIZER;   // the picker's list and the export's note
static struct { int n, page, confirm, closing, ptr, row; dm_save_entry e[SP_MAX], pick; } g_sp = {.ptr = -1};
static char g_sv_note[96];
int dm_save_note(char *out, int cap) { pthread_mutex_lock(&g_sp_mu); snprintf(out, (size_t)cap, "%s", g_sv_note); pthread_mutex_unlock(&g_sp_mu); return atomic_load(&g_sv_st); }
static void *export_run(void *a) {
    (void)a; char name[64], err[600]; int r = dm_saves_export("", name, sizeof name, err, sizeof err);
    pthread_mutex_lock(&g_sp_mu); snprintf(g_sv_note, sizeof g_sv_note, "%s", r ? err : name); pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sv_st, !r ? OVX_DONE : r == -ENOENT ? OVX_NOSAVE : OVX_FAILED);
    atomic_fetch_add(&g_fps_ver, 1);   // the export's name changes while its outcome stays DONE: flip the cache-key toggle so the row is redrawn
    dm_overlay_redraw();
    return NULL;
}
static void save_export(void) {
    pthread_t t; atomic_store(&g_sv_st, OVX_BUSY); dm_overlay_redraw();
    if (pthread_create(&t, NULL, export_run, NULL)) { atomic_store(&g_sv_st, OVX_FAILED); LOG("[RED] [saves] cannot start the export"); } else pthread_detach(t);
}
static void sp_changed(void) { atomic_fetch_add(&g_sp_ver, 1); dm_overlay_redraw(); }
static int sp_on_page(void) { int k = g_sp.n - g_sp.page * SP_PER; return k < 0 ? 0 : k > SP_PER ? SP_PER : k; }   // the caller holds g_sp_mu
static int sp_selectable(int row) {   // the rows a controller and a finger can choose
    pthread_mutex_lock(&g_sp_mu);
    int ok = g_sp.closing ? 0 : g_sp.confirm ? row == OVM_VIEW_ROWS - 2 || row == OVM_VIEW_ROWS - 1 : (row >= 1 && row <= sp_on_page()) || row == OVM_VIEW_ROWS - 1;
    pthread_mutex_unlock(&g_sp_mu); return ok;
}
static void sp_open(void) {
    pthread_mutex_lock(&g_sp_mu);
    int n = g_sp.n = dm_saves_list(g_sp.e, SP_MAX); g_sp.page = g_sp.confirm = g_sp.closing = 0; g_sp.ptr = -1;
    pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, n ? 1 : OVM_VIEW_ROWS - 1); atomic_store(&g_sp_on, 1); sp_changed();
    LOG("[saves] picker opened: %d saves in %s", n, dm_saves_dir());
}
static void sp_back(void) {   // the confirmation → the list → the menu (nothing once the import is under way)
    pthread_mutex_lock(&g_sp_mu); int closing = g_sp.closing, confirm = g_sp.confirm; if (!closing) g_sp.confirm = 0; g_sp.ptr = -1; pthread_mutex_unlock(&g_sp_mu);
    if (closing) return;
    dm_haptics_android_tap();
    if (confirm) { atomic_store(&g_sp_hi, 1); sp_changed(); return; }
    atomic_store(&g_sp_on, 0); atomic_store(&g_menu_hi, -1); dm_overlay_redraw();
}
static void *sp_end(void *a) {   // the panel's note shows for a moment, then the app ends; the next start imports the save (saves_android.c dm_saves_start)
    (void)a; sleep(3); LOG("[saves] the app ends for the import"); _exit(0);
}
static void sp_do(int row) {
    if (!sp_selectable(row)) return;
    dm_haptics_android_tap();
    if (row == OVM_VIEW_ROWS - 1) { sp_back(); return; }
    pthread_mutex_lock(&g_sp_mu);
    if (!g_sp.confirm) { g_sp.pick = g_sp.e[g_sp.page * SP_PER + row - 1]; g_sp.confirm = 1; pthread_mutex_unlock(&g_sp_mu); atomic_store(&g_sp_hi, OVM_VIEW_ROWS - 2); sp_changed(); return; }
    char name[64]; snprintf(name, sizeof name, "%s", g_sp.pick.name);
    pthread_mutex_unlock(&g_sp_mu);
    if (dm_saves_request_import(name)) return;
    pthread_mutex_lock(&g_sp_mu); g_sp.closing = 1; pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, -1); sp_changed();
    pthread_t t; if (pthread_create(&t, NULL, sp_end, NULL)) sp_end(NULL); else pthread_detach(t);
}
static void sp_page(int d) {
    pthread_mutex_lock(&g_sp_mu); int pages = (g_sp.n + SP_PER - 1) / SP_PER, p = g_sp.page + d, ok = !g_sp.confirm && !g_sp.closing && p >= 0 && p < pages;
    if (ok) g_sp.page = p;
    int k = sp_on_page(); pthread_mutex_unlock(&g_sp_mu);
    if (!ok) return;
    int hi = atomic_load(&g_sp_hi); if (hi >= 1 && hi < OVM_VIEW_ROWS - 1 && hi > k) atomic_store(&g_sp_hi, k);
    dm_haptics_android_tap(); sp_changed();
}
static void sp_key(uint64_t bit) {
    int hi = atomic_load(&g_sp_hi);
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_VIEW_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_VIEW_ROWS - 1 : 0) : (hi + (bit == DM_BTN_UP ? OVM_VIEW_ROWS - 1 : 1)) % OVM_VIEW_ROWS; if (sp_selectable(hi)) break; }
        if (sp_selectable(hi)) { atomic_store(&g_sp_hi, hi); sp_changed(); }
    } else if (bit == DM_BTN_LEFT || bit == DM_BTN_L || bit == DM_BTN_ZL) sp_page(-1);
    else if (bit == DM_BTN_RIGHT || bit == DM_BTN_R || bit == DM_BTN_ZR) sp_page(1);
    else if (bit == DM_BTN_A) sp_do(hi);
    else if (bit == DM_BTN_B) sp_back();
}
static void sp_touch(const struct dm_front_input *in, float W, float H) {   // a row is done when the finger that went down on it lifts there; outside the panel goes back
    int act = in->action, ai = in->action_pointer;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = in->p[i].id & 31;
    int row = ov_menu_row_at(in->p[i].x, in->p[i].y, W, H);
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_sp.ptr >= 0) return;
        g_sp.ptr = id; g_sp.row = row;
        if (sp_selectable(row)) { atomic_store(&g_sp_hi, row); sp_changed(); }
    } else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && id == g_sp.ptr) {
        int down = g_sp.row; g_sp.ptr = -1;
        if (row == down && row == -2) sp_back(); else if (row == down) sp_do(row);
    } else if (act == AMOTION_EVENT_ACTION_CANCEL) g_sp.ptr = -1;
}
static void sp_size(char *out, int cap, const dm_save_entry *s) {
    if (dm_ui_zh()) {
        if (s->bytes >= 1 << 20) snprintf(out, (size_t)cap, "%ld 个文件，%.1f MB", s->files, s->bytes / 1048576.0);
        else snprintf(out, (size_t)cap, "%ld 个文件，%lld KB", s->files, (s->bytes + 1023) / 1024);
    } else {
        if (s->bytes >= 1 << 20) snprintf(out, (size_t)cap, "%ld file%s, %.1f MB", s->files, s->files == 1 ? "" : "s", s->bytes / 1048576.0);
        else snprintf(out, (size_t)cap, "%ld file%s, %lld KB", s->files, s->files == 1 ? "" : "s", (s->bytes + 1023) / 1024);
    }
}
#define SP_ROW(i, st, ...) do { rows[i].style = st; snprintf(rows[i].left, sizeof rows[i].left, __VA_ARGS__); } while (0)
int dm_save_rows(ov_srow rows[OVM_VIEW_ROWS]) {   // (gfx_vk_present.c ov_save_panel)
    if (!atomic_load(&g_sp_on)) return 0;
    memset(rows, 0, sizeof(ov_srow) * OVM_VIEW_ROWS);
    pthread_mutex_lock(&g_sp_mu);
    if (g_sp.closing) {
        SP_ROW(0, OVS_TITLE, "%s", TR("Importing the save", "正在导入存档")); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "%s", TR("The game closes now. Open it again:", "游戏即将关闭，请重新打开："));
        SP_ROW(3, OVS_NOTE, "%s", TR("the save is imported as it starts.", "启动时将自动导入该存档。"));
    } else if (g_sp.confirm) {
        SP_ROW(0, OVS_TITLE, "%s", TR("Import this save?", "确定导入此存档？")); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "%s", TR("Your current save is exported first,", "会先导出当前存档，"));
        SP_ROW(3, OVS_NOTE, "%s", TR("then the game closes: open it again.", "随后关闭游戏，请重新打开。"));
        SP_ROW(OVM_VIEW_ROWS - 2, OVS_BUTTON, "%s", TR("Import and close", "导入并关闭")); SP_ROW(OVM_VIEW_ROWS - 1, OVS_BACK, "%s", TR("Cancel", "取消"));
    } else {
        int pages = (g_sp.n + SP_PER - 1) / SP_PER, k = sp_on_page();
        SP_ROW(0, OVS_TITLE, "%s", TR("Import a save", "导入存档"));
        if (pages > 1) { if (dm_ui_zh()) snprintf(rows[0].right, sizeof rows[0].right, "第 %d / %d 页", g_sp.page + 1, pages); else snprintf(rows[0].right, sizeof rows[0].right, "page %d of %d", g_sp.page + 1, pages); }
        for (int j = 0; j < k; j++) { const dm_save_entry *s = &g_sp.e[g_sp.page * SP_PER + j]; SP_ROW(1 + j, OVS_ITEM, "%s", s->name); sp_size(rows[1 + j].right, sizeof rows[1 + j].right, s); }
        if (!g_sp.n) {
            const char *d = strstr(dm_saves_dir(), "Android/data/");
            SP_ROW(1, OVS_NOTE, "%s", TR("No saves yet. Export one, or put a save folder", "暂无存档。请先导出，或将存档文件夹"));
            SP_ROW(2, OVS_NOTE, "%s", TR("(a console's, as its save tools copy it) in", "放入以下目录："));
            SP_ROW(3, OVS_NOTE, "%s", d ? d : dm_saves_dir());
        }
        SP_ROW(OVM_VIEW_ROWS - 1, OVS_BACK, "%s", TR("Back", "返回"));
    }
    pthread_mutex_unlock(&g_sp_mu);
    return 1;
}

// ---- the layout editor (overlay_layout.h OVE_*): opened from the menu, the game stays held. A finger on a control chooses it and drags it; a second finger
// pinches it bigger or smaller; - and + resize the chosen control, or every control when none is chosen; Reset puts the layout's places and sizes back;
// Save keeps the editor's layout (settings.txt, the next start too) and Cancel throws it away, asking first when something changed. Either goes back to the
// menu. A controller: + saves, B cancels; in the prompt A throws away and B goes back to editing. It edits the layout in use (tablet or phone) ----
static struct { int ptr, ptr2, sel, held, prompt, dirty, bdown, bar, ox, oy; float gx, gy, d0, s0; int set0, head, moved; float x0, y0; } g_ed = {-1, -1, -1, -1};   // (c3edpad1) set0: the pad in use when the editor opened; head: the finger went down on the toolbar's first row; moved: past the few pixels of a tap (from x0, y0)
   // (patch-c3wsel1) ox, oy: the chosen control's place before the drag   // bar: ptr went down on the toolbar or prompt
static int ed_wheel_ok(int sel) {   // (patch-c3wsel1) the chosen control can go in (or come out of) the wheel: a button, on the game's pad, with a wheel in the layout
    if (sel < 0 || sel >= OV_N || atomic_load(&g_cset) != 0 || !ov_c3_wheel_can(&OV_CTLS[sel])) return 0;
    int w = 0; for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && OV_CTLS[i].btn == DM_C3_BTN_WHEEL) w = 1;
    return w && (whl_has(1, sel) || whl_count(1) < OV_C3_WHEEL_N);
}
static struct { int item, hover, outside; float fx, fy; } g_we = {-1, -1, 0, 0, 0};
static _Atomic int g_we_open, g_we_item = -1, g_we_hover = -1, g_we_fx, g_we_fy;
static int g_we_keep;   // (c3croce4) the wheel was open when a key was picked: it stays open while that key is dragged and after, until a touch on nothing or on a toolbar's pad
static _Atomic int g_we_lit;   // (c3croce5) a key that can go in the wheel is being dragged: 1 the wheel's key is lit, 2 brighter, the finger is on its area
int dm_c3_we_lit(void) { return atomic_load(&g_edit) && !atomic_load(&g_we_open) ? atomic_load(&g_we_lit) : 0; }
static _Atomic int64_t g_we_ton;   // since when the dragged key's finger has been on the wheel's own key, 0: it is not
static _Atomic int g_we_near;   // (c3wheeldrag2) the dragged key has come to the wheel: it opens (and stays open while the finger is over it)
static int ed_wheel_ok_any(int sel) {   // (patch-c3wsel2) a button that can go in the wheel (a full wheel too: dropped on a place, it swaps)
    if (sel < 0 || sel >= OV_N || atomic_load(&g_cset) != 0 || !ov_c3_wheel_can(&OV_CTLS[sel])) return 0;
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && OV_CTLS[i].btn == DM_C3_BTN_WHEEL) return 1;
    return 0;
}
static void we_show(void);
// (c3edpad1) undo: the editor's whole state (the four pads, the wheel, the pad shown) before each change, the last 24. A change that changed nothing is not kept
typedef struct { int c[CSETS][2][DM_AOV_N][CUST_K], w[OV_C3_WHEEL_N], set; } ed_snap_t;
static ed_snap_t g_ed_undo[24], g_ed_was; static int g_ed_un;
static void ed_snap(ed_snap_t *s) {
    for (int k = 0; k < CSETS; k++) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int q = 0; q < CUST_K; q++) s->c[k][l][i][q] = atomic_load(&g_custs[k][1][l][i][q]);
    for (int k = 0; k < OV_C3_WHEEL_N; k++) s->w[k] = atomic_load(&g_whl[1][k]);
    s->set = atomic_load(&g_cset);
}
static int ed_same(const ed_snap_t *a, const ed_snap_t *b) { return !memcmp(a->c, b->c, sizeof a->c) && !memcmp(a->w, b->w, sizeof a->w); }
static void ed_push(void) {
    if (g_ed_un == (int)(sizeof g_ed_undo / sizeof *g_ed_undo)) { memmove(g_ed_undo, g_ed_undo + 1, sizeof g_ed_undo - sizeof *g_ed_undo); g_ed_un--; }
    ed_snap(&g_ed_undo[g_ed_un++]);
}
static void ed_push_done(void) {   // after the change: the state before it goes if nothing changed
    static ed_snap_t now; if (!g_ed_un) return;
    ed_snap(&now); if (ed_same(&now, &g_ed_undo[g_ed_un - 1])) g_ed_un--;
    g_ed.dirty = !ed_same(&now, &g_ed_was);
}
static void ed_set(int set) {   // the pad shown in the editor
    void dm_c3_ctx_edit(int) __attribute__((weak)); if (!dm_c3_ctx_edit || !dm_is_c3()) return;
    atomic_store(&g_cset, set); dm_c3_ctx_edit(set); g_ed.sel = -1; g_we.item = g_we.hover = -1; g_we_near = g_we_keep = 0; atomic_store(&g_we_ton, 0); atomic_fetch_add(&g_cust_ver, 1);
}
static float ed_size(int l, int i);
static float ed_base(int i) {   // the user: the same number in the editor, the same size on the screen. How big control i's picture is at size 1, of a large key (its tile in the theme's sheet): the number is of what one sees
    const ov_ctl *c = &OV_LAYOUTS[1][i]; int set = atomic_load(&g_cset); if (!dm_is_c3() || c->kind != OV_BUTTON || set == 4 || dm_overlay_layout() != 1) return 1;
    switch (c->btn) {
    case DM_C3_BTN_GRENADE: case DM_C3_BTN_NIGHTVIS: case DM_C3_BTN_WEAPONMENU: return 66 / 81.f;
    case DM_BTN_RS: return set ? 1 : 60 / 81.f;
    case DM_C3_BTN_WHEEL: return 0.97f;
    case DM_BTN_UP: case DM_BTN_DOWN: case DM_BTN_LEFT: case DM_BTN_RIGHT: return set ? 55 / 81.f : 1;   // the menus' arrows
    default: return 1; }
}
int dm_c3_ed_pct(void);
int dm_c3_ed_pct(void) { int i = g_ed.sel; return i < 0 ? 100 : (int)lroundf(ed_size(dm_overlay_layout(), i) * ed_base(i) * 20) * 5; }   // the number shown (gfx_vk_present.c)
static void ed_publish(void) { we_show(); int hid = g_ed.sel >= 0 && atomic_load(&g_cust[1][dm_overlay_layout()][g_ed.sel][3]);
    atomic_store(&g_ed_st, (g_ed.sel >= 0 && atomic_load(&g_cset) == 0 && !dm_c3_cross_off() && whl_has(1, g_ed.sel) ? OVE_SEL_WHEEL : 0) | (ed_wheel_ok(g_ed.sel) ? OVE_WHEEL_OK : 0) | g_ed.prompt | g_ed.dirty << 1 | (atomic_load(&g_set_grid) ? OVE_GRID_ON : 0) | (hid ? OVE_SEL_HIDDEN : 0) | (g_ed.held + 1) << 4 | (g_ed.sel + 1) << 8
        | (atomic_load(&g_cset) & 3) << 22 | (atomic_load(&g_cset) >> 2 & 1) << 19 | (g_ed.ptr >= 0 && !g_ed.bar && (g_ed.moved || g_ed.ptr2 >= 0) ? OVE_DRAGGING : 0) | (g_ed_un > 0 ? OVE_UNDO_OK : 0)
        | (g_ed.sel >= 0 ? (int)lroundf((ed_size(dm_overlay_layout(), g_ed.sel) * ed_base(g_ed.sel) - 0.5f) * 20) & 31 : 10) << 26); dm_overlay_redraw(); }
static void c3_car_start(int l, int i) {   // (c3auto) the editor's copy: the vehicle pad's own places where the player has none
    float x, y, z; _Atomic int *c = g_custs[4][1][l][i]; if (!c3_car_place(l, i, &x, &y, &z)) return;
    if (!atomic_load(&c[0]) || !atomic_load(&c[1])) { atomic_store(&c[0], 1 + (int)lroundf(x * 10000)); atomic_store(&c[1], 1 + (int)lroundf(y * 10000)); }
    if (!atomic_load(&c[2])) atomic_store(&c[2], (int)lroundf(z * 1000));
}
static void ed_open(void) {
    for (int s = 0; s < CSETS; s++) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_custs[s][1][l][i][k], atomic_load(&g_custs[s][0][l][i][k]));   // (c3edpad1) all four pads
    for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) c3_car_start(l, i);
    for (int s = 1; s < CSETS; s++) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) {   // (patch-c3ctx3) a context's pad: its controls start where the game's are
        _Atomic int *c = g_custs[s][1][l][i], *g = g_custs[0][0][l][i];
        if (!atomic_load(&c[0]) || !atomic_load(&c[1])) { atomic_store(&c[0], atomic_load(&g[0])); atomic_store(&c[1], atomic_load(&g[1])); }
        if (!atomic_load(&c[2])) atomic_store(&c[2], atomic_load(&g[2]));
    }
    for (int k = 0; k < OV_C3_WHEEL_N; k++) atomic_store(&g_whl[1][k], atomic_load(&g_whl[0][k]));   // (patch-c3wsel1)
    g_we.item = g_we.hover = -1;   // (patch-c3wsel2)
    g_ed.ptr = g_ed.ptr2 = g_ed.sel = g_ed.held = g_ed.bdown = -1; g_ed.prompt = g_ed.dirty = g_ed.bar = g_ed.head = g_ed.moved = 0; g_menu_ptr = -1;
    g_ed.set0 = atomic_load(&g_cset); g_ed_un = 0; ed_set(g_ed.set0); ed_snap(&g_ed_was);   // (c3edpad1)
    atomic_store(&g_edit, 1); atomic_fetch_add(&g_cust_ver, 1); ed_publish();
    LOG("[overlay] layout editor opened (%s layout, pad %s)", LAYOUT_NAMES[dm_overlay_layout()], atomic_load(&g_cset) ? CSET_NAMES[atomic_load(&g_cset)] : "game");
}
static void ed_close(int save) {
    if (save) { static ed_snap_t now; ed_snap(&now);   // (c3edpad1) the pads that changed: one never touched keeps following the game's
        for (int s = 0; s < CSETS; s++) if (memcmp(now.c[s], g_ed_was.c[s], sizeof now.c[s])) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_custs[s][0][l][i][k], now.c[s][l][i][k]); }
    if (save) for (int k = 0; k < OV_C3_WHEEL_N; k++) atomic_store(&g_whl[0][k], atomic_load(&g_whl[1][k]));   // (patch-c3wsel1)
    g_we.item = g_we.hover = -1; g_we_near = g_we_keep = 0; atomic_store(&g_we_ton, 0); atomic_store(&g_we_open, 0); atomic_store(&g_we_item, -1);   // (patch-c3wsel2)
    { void dm_c3_ctx_edit(int) __attribute__((weak)); atomic_store(&g_cset, g_ed.set0); if (dm_c3_ctx_edit) dm_c3_ctx_edit(-1); }   // (c3edpad1) back to the pad in use
    atomic_store(&g_edit, 0); atomic_fetch_add(&g_cust_ver, 1); g_menu_ptr = -1; atomic_store(&g_menu_hi, -1);
    if (save) settings_save();
    dm_haptics_android_tap(); dm_overlay_redraw();
    LOG("[overlay] layout editor closed: %s", save ? "the layout is saved" : g_ed.dirty ? "the changes are thrown away" : "no changes");
}
static void ed_cancel(void) { if (g_ed.dirty && !g_ed.prompt) { g_ed.prompt = 1; g_ed.held = -1; dm_haptics_android_tap(); ed_publish(); } else if (!g_ed.prompt) ed_close(0); }
static float ed_size(int l, int i) { int z = atomic_load(&cust_of(1, l, i)[2]); return z ? z / 1000.0f : 1; }
static void ed_resize(int l, int i, float s) { s = fminf(fmaxf(s, OVE_SCALE_MIN), OVE_SCALE_MAX); atomic_store(&cust_of(1, l, i)[2], (int)lroundf(s * 1000)); g_ed.dirty = 1; }
static void whl_out(int ctl) {   // (patch-c3wsel2) back on the pad, shown (it may have been hidden for the old fixed wheel)
    for (int l = 0; l < 2; l++) atomic_store(&g_cust[1][l][ctl][3], 0);
}
static void whl_put(int sel, int in) {   // (patch-c3wsel1) the toolbar's button: sel into the first empty place, or taken out (its place stays empty)
    int k = whl_slot(1, sel);
    if (in && k < 0) { for (k = 0; k < OV_C3_WHEEL_N && atomic_load(&g_whl[1][k]); k++) {} if (k == OV_C3_WHEEL_N) return; atomic_store(&g_whl[1][k], sel + 1); }
    else if (!in && k >= 0) { atomic_store(&g_whl[1][k], 0); whl_out(sel); }
    else return;
    g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1);
    LOG("[c3wheel] editor: %s %s the wheel (%d icons)", OV_CTLS[sel].name, in ? "put in" : "taken out of", whl_count(1));
}
static void whl_to(int ctl, int slot) {   // (patch-c3wsel2) ctl into place slot: from another place, the two swap; from the pad, the one there goes back to the pad
    int from = whl_slot(1, ctl), there = atomic_load(&g_whl[1][slot]) - 1;
    if (from == slot) return;
    atomic_store(&g_whl[1][slot], ctl + 1);
    if (from >= 0) atomic_store(&g_whl[1][from], there >= 0 ? there + 1 : 0);
    else if (there >= 0) whl_out(there);
    g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1);
    LOG("[c3wheel] editor: %s to place %d%s", OV_CTLS[ctl].name, slot + 1, there >= 0 ? (from >= 0 ? " (swapped)" : " (the one there back on the pad)") : "");
}
// (patch-c3wsel2) the wheel in the editor: open while the wheel's button is chosen, while a button that can go in is dragged, and while one of its icons is
// dragged. g_we: the icon dragged out of a place (its control, -1 none), the finger, the place under it (-1 none), whether it is out of the disc
int dm_c3_wheel_ed(int *item, float *fx, float *fy, int *hover) {   // gfx_vk_present.c: 1 the editor's wheel is shown
    *item = atomic_load(&g_we_item); *fx = (float)atomic_load(&g_we_fx); *fy = (float)atomic_load(&g_we_fy); *hover = atomic_load(&g_we_hover);
    return atomic_load(&g_edit) && atomic_load(&g_we_open);
}
static int we_wheel_ctl(void) { for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && OV_CTLS[i].btn == DM_C3_BTN_WHEEL) return i; return -1; }
static int we_place_at(float x, float y, float W, float H, int *outside) {   // the place under (x, y), -1 none; *outside: beyond the wheel's disc
    int w = we_wheel_ctl(); *outside = 1; if (w < 0) return -1;
    float g[4]; ov_c3_wheel_geom(&OV_CTLS[w], W, H, g);
    float d = hypotf(x - g[0], y - g[1]); *outside = d > ov_c3_wheel_outer(g) * 1.05f;
    for (int k = 0; k < OV_C3_WHEEL_N; k++) { float a = ov_c3_wheel_angle(k, OV_C3_WHEEL_N);
        if (hypotf(x - (g[0] + cosf(a) * g[2]), y - (g[1] + sinf(a) * g[2])) < g[3] * 0.8f) return k; }
    return -1;
}
static void we_show(void) {   // what the drawing reads
    int w = we_wheel_ctl(), dragging = g_ed.ptr >= 0 && !g_ed.bar && g_ed.sel >= 0 && g_ed.ptr2 < 0 && ed_wheel_ok_any(g_ed.sel);
    if (!dragging) { g_we_near = 0; atomic_store(&g_we_ton, 0); }   // (c3wheeldrag2) let go: closed again until the next key comes near
    atomic_store(&g_we_open, atomic_load(&g_cset) == 0 && w >= 0 && !dm_c3_cross_off() && (g_we.item >= 0 || g_ed.sel == w || g_we_keep || (dragging && g_we_near)));   // (c3cross4) the cross off: no wheel in the editor either
    atomic_store(&g_we_lit, dragging && g_ed.moved && g_ed.sel != w && w >= 0 && !dm_c3_cross_off() ? atomic_load(&g_we_ton) ? 2 : 1 : 0);
    atomic_store(&g_we_item, g_we.item); atomic_store(&g_we_hover, g_we.hover); atomic_store(&g_we_fx, (int)g_we.fx); atomic_store(&g_we_fy, (int)g_we.fy);
}
static void *we_hold(void *a) {   // (c3croce4) the user: no key could be put in the wheel. A finger held still sends no move, so its 0.4 s were never seen to pass: they are counted here
    int64_t t = *(int64_t *)a; free(a); struct timespec d = {0, 410000000L}; nanosleep(&d, NULL);
    if (atomic_load(&g_we_ton) == t && atomic_load(&g_edit) && !dm_c3_cross_off()) { g_we_near = 1; atomic_store(&g_we_open, 1); dm_haptics_android_tap(); dm_overlay_redraw(); }
    return NULL;
}
static int ed_factory(int l) {   // (c3edpad2) Reset: the pad's places as a new port has them (the tool's porter/mods/<title ID>/settings.txt), not the bare table's, where every key of a menu's pad shows. 0: no such file
    if (atomic_load(&g_cset) == 4) { for (int i = 0; i < OV_N; i++) c3_car_start(l, i); return OV_N; }   // (c3auto)
    char p[700], line[256]; int n = 0, set = atomic_load(&g_cset); snprintf(p, sizeof p, "%s/../../tool/porter/mods/%016llX/settings.txt", g_root, (unsigned long long)DM_GAME_PROGRAM_ID);
    FILE *f = fopen(p, "r"); if (!f) { LOG("[overlay] reset: no starting layout at %s, the plain one", p); return 0; }
    char pre[24]; if (set) snprintf(pre, sizeof pre, "ui@%s=", CSET_NAMES[set]); else snprintf(pre, sizeof pre, "ui=");
    while (fgets(line, sizeof line, f)) { char lay[16], name[32]; int x, y, z, hid = 0, i;
        if (!set && !strncmp(line, "wheel=", 6)) {   // (c3reset1) the cross's four actions too: left as the player had them, a key put back at its starting place lay under the cross, and the ones in the cross did not come back
            char *q = line + 6; for (int k = 0; k < OV_C3_WHEEL_N; k++) { char nm[32]; int len = (int)strcspn(q, ",\r\n"); snprintf(nm, sizeof nm, "%.*s", len, q); int c = len ? ctl_named(nm) : -1;
                atomic_store(&g_whl[1][k], c >= 0 && ov_c3_wheel_can(&OV_LAYOUTS[0][c]) ? c + 1 : 0); q += len; if (*q == ',') q++; }
            continue; }
        if (strncmp(line, pre, strlen(pre))) continue;
        if (sscanf(line + strlen(pre), "%15[^,],%31[^,],%d,%d,%d,%d", lay, name, &x, &y, &z, &hid) < 5 || strcmp(lay, LAYOUT_NAMES[l]) || (i = ctl_named(name)) < 0) continue;
        if (x >= 0 && x <= 10000 && y >= 0 && y <= 10000) { atomic_store(&g_cust[1][l][i][0], x + 1); atomic_store(&g_cust[1][l][i][1], y + 1); }
        if (z >= OVE_SCALE_MIN * 1000 && z <= OVE_SCALE_MAX * 1000) atomic_store(&g_cust[1][l][i][2], z);
        atomic_store(&g_cust[1][l][i][3], hid == 1 && OV_LAYOUTS[l][i].kind != OV_MENU); n++; }
    fclose(f); LOG("[overlay] reset: %d places from the starting layout", n); return n;
}
static void ed_do(int b) {
    int l = dm_overlay_layout(), change = b == OVE_SMALLER || b == OVE_BIGGER || b == OVE_RESET || b == OVE_HIDE || b == OVE_WHEEL;
    if (b == OVE_PREV || b == OVE_NEXT) { ed_set((atomic_load(&g_cset) + (b == OVE_NEXT ? 1 : CSETS - 1)) % CSETS); dm_haptics_android_tap(); ed_publish(); return; }   // (c3edpad1)
    if (b == OVE_UNDO) {
        if (g_ed_un > 0) { const ed_snap_t *s = &g_ed_undo[--g_ed_un]; if (atomic_load(&g_cset) != s->set) ed_set(s->set);
            for (int k = 0; k < CSETS; k++) for (int q = 0; q < 2; q++) for (int i = 0; i < OV_N; i++) for (int z = 0; z < CUST_K; z++) atomic_store(&g_custs[k][1][q][i][z], s->c[k][q][i][z]);
            for (int k = 0; k < OV_C3_WHEEL_N; k++) atomic_store(&g_whl[1][k], s->w[k]);
            g_ed.dirty = !ed_same(s, &g_ed_was); atomic_fetch_add(&g_cust_ver, 1); }
        dm_haptics_android_tap(); ed_publish(); return;
    }
    if (change) ed_push();
    if (b == OVE_SMALLER || b == OVE_BIGGER) { for (int i = 0; i < OV_N; i++) if (g_ed.sel < 0 ? !(OV_LAYOUTS[l][i].kind == OV_MENU && ov_c3_hub_on()) : i == g_ed.sel) ed_resize(l, i, (roundf(ed_size(l, i) * ed_base(i) * 20) / 20 + (b == OVE_BIGGER ? 0.05f : -0.05f)) / ed_base(i));
        atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_RESET) { for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_cust[1][l][i][k], 0); ed_factory(l); g_ed.sel = -1; g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_HIDE) {   // the chosen control hidden in play, or shown again (the menu button stays: it opens this editor)
        if (g_ed.sel < 0 || (!atomic_load(&g_cust[1][l][g_ed.sel][3]) && ov_ed_keep(&OV_LAYOUTS[l][g_ed.sel], dm_is_c3() ? atomic_load(&g_cset) : 0))) { ed_push_done(); ed_publish(); return; }
        _Atomic int *h = &g_cust[1][l][g_ed.sel][3]; atomic_store(h, !atomic_load(h)); g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1);
        LOG("[overlay] %s %s", OV_LAYOUTS[l][g_ed.sel].name, atomic_load(h) ? "hidden" : "shown again");
    }
    else if (b == OVE_CROSS) {   // (c3edcross1) Action cross on / off, as the Crysis tab's row (saved at once): off, the wheel goes and its actions are keys to place
        (void)dm_c3_act(); int v = atomic_load(&g_c3act); atomic_store(&g_c3act, v == 1 ? 0 : 1); g_ed.sel = -1; atomic_fetch_add(&g_fps_ver, 1); atomic_fetch_add(&g_cust_ver, 1); settings_save();
    }
    else if (b == OVE_WHEEL) { if (!ed_wheel_ok(g_ed.sel)) { ed_push_done(); ed_publish(); return; } int in = !whl_has(1, g_ed.sel); whl_put(g_ed.sel, in); if (in) g_ed.sel = -1; }   // (c3menu5: the button is back) (patch-c3wsel1; c3gone1: put in, it leaves the pad)
    else if (b == OVE_GRID) { atomic_store(&g_set_grid, !atomic_load(&g_set_grid)); settings_save(); }   // a setting, saved now: Cancel does not undo it
    else if (b == OVE_CANCEL) { ed_cancel(); return; }
    else if (b == OVE_SAVE) { ed_close(1); return; }
    else if (b == OVE_DISCARD) { ed_close(0); return; }
    else if (b == OVE_KEEP) g_ed.prompt = 0;
    if (change) ed_push_done();
    dm_haptics_android_tap(); ed_publish();
}
static void ed_key(uint64_t bit) {
    if (g_ed.prompt) { if (bit == DM_BTN_A) ed_do(OVE_DISCARD); else if (bit == DM_BTN_B) ed_do(OVE_KEEP); return; }
    if (bit == DM_BTN_L) ed_do(OVE_PREV); else if (bit == DM_BTN_R) ed_do(OVE_NEXT); else if (bit == DM_BTN_PLUS) ed_do(OVE_SAVE); else if (bit == DM_BTN_B) ed_do(OVE_CANCEL);
}
static void ed_drag(float x, float y, float W, float H) {   // the chosen control's centre follows the finger, kept on the screen
    int l = dm_overlay_layout(); float b[4]; ov_box(&OV_LAYOUTS[l][g_ed.sel], W, H, b);
    float fx, fy; ov_drag_place(x + g_ed.gx, y + g_ed.gy, b[2], b[3], W, H, atomic_load(&g_set_grid) ? OVE_GRID_ROWS : 0, &fx, &fy);   // (against the band, if any)
    cust_place(1, l, g_ed.sel, fx, fy); g_ed.dirty = 1;
}
static _Atomic int g_ed_low;   // nx2arm-c3 (c3edlow1)
int dm_overlay_ed_low(void) { return atomic_load(&g_edit) && atomic_load(&g_ed_low); }
static void ed_low_update(int l, float W, float H) {   // the toolbar goes to the bottom while the chosen control overlaps its own place at the top
    int low = 0; float r[4], b[4]; ov_ed_rect_top(W, H, r);
    if (g_ed.sel >= 0) { ov_box(&OV_LAYOUTS[l][g_ed.sel], W, H, b); float hh = b[3] > 0 ? b[3] : b[2];
        low = b[0] + b[2] > r[0] && b[0] - b[2] < r[0] + r[2] && b[1] + hh > r[1] && b[1] - hh < r[1] + r[3]; }
    atomic_store(&g_ed_low, low);
}
static void ed_touch(const struct dm_front_input *in, float W, float H) {   // the prompt's buttons, else the toolbar's, else the controls
    int act = in->action, ai = in->action_pointer;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = in->p[i].id & 31, l = dm_overlay_layout();
    float x = in->p[i].x, y = in->p[i].y, tb[4], pr[4]; ov_ed_rect(W, H, tb); ov_ed_prompt_rect(W, H, pr);
    int at = g_ed.prompt ? ov_ed_button_at(x, y, pr, OVE_DISCARD, 2) : ov_ed_button_at(x, y, tb, 0, OVE_N);   // a button under the finger
    int on_bar = !g_ed.prompt && x >= tb[0] && x < tb[0] + tb[2] && y >= tb[1] && y < tb[1] + tb[3];
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_ed.prompt || (on_bar && (at >= 0 || ctl_at(x, y, W, H) < 0))) {   // a button: done when the finger lifts on it (c3edlow1: a control under the toolbar, not on a button, is picked)
            if (g_ed.ptr < 0) { g_ed.bdown = at; g_ed.ptr = id; g_ed.held = at; g_ed.bar = 1; g_ed.x0 = x; g_ed.y0 = y; g_ed.head = !g_ed.prompt && on_bar && y < tb[1] + tb[3] * OVE_HEAD; ed_publish(); }   // (the chosen control stays chosen for - and +)
            return;
        }
        if (g_ed.ptr >= 0 && !g_ed.bar && g_ed.sel >= 0 && g_ed.ptr2 < 0) {   // a second finger: the pinch, from the two fingers' distance now
            for (int k = 0; k < in->pointers; k++) if ((in->p[k].id & 31) == g_ed.ptr)
                g_ed.d0 = hypotf(x - in->p[k].x, y - in->p[k].y);
            g_ed.ptr2 = id; g_ed.s0 = ed_size(l, g_ed.sel); return;
        }
        if (g_ed.ptr >= 0) return;
        if (atomic_load(&g_we_open) && g_we.item < 0) {   // (patch-c3wsel2) a finger on an icon of the open wheel: that icon is dragged (to another place, or out)
            int out, k = we_place_at(x, y, W, H, &out), v = k >= 0 ? atomic_load(&g_whl[1][k]) : 0;
            if (v > 0) { ed_push(); g_we.item = v - 1; g_we.hover = k; g_we.outside = 0; g_we.fx = x; g_we.fy = y; g_ed.ptr = id; g_ed.bar = 0; g_ed.bdown = -1; dm_haptics_android_tap(); ed_publish(); return; }
        }
        int c = ctl_at(x, y, W, H); g_we_keep = atomic_load(&g_we_open) && c >= 0 && c != we_wheel_ctl() && ed_wheel_ok_any(c); g_ed.sel = c; g_ed.ptr = c >= 0 ? id : -1; g_ed.bdown = -1; g_ed.bar = 0;   // a control is chosen (nothing: none is)
        ed_low_update(l, W, H);
        g_ed.moved = 0; g_ed.x0 = x; g_ed.y0 = y; if (c >= 0) ed_push();   // (c3edpad1)
        if (c >= 0) { float b[4]; ov_box(&OV_LAYOUTS[l][c], W, H, b); g_ed.gx = b[0] - x; g_ed.gy = b[1] - y; dm_haptics_android_tap();
            g_ed.ox = atomic_load(&g_cust[1][l][c][0]); g_ed.oy = atomic_load(&g_cust[1][l][c][1]); }   // (patch-c3wsel1)
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_MOVE) {
        float px[2] = {0, 0}, py[2] = {0, 0}; int got = 0;
        for (int k = 0; k < in->pointers; k++) {
            int pid = in->p[k].id & 31, w = pid == g_ed.ptr ? 0 : pid == g_ed.ptr2 ? 1 : -1; if (w < 0) continue;
            px[w] = in->p[k].x; py[w] = in->p[k].y; got |= 1 << w;
        }
        if (g_ed.ptr >= 0 && g_ed.bar) {   // on a button: it stays lit while the finger is on it
            if (got & 1) { int a = g_ed.prompt ? ov_ed_button_at(px[0], py[0], pr, OVE_DISCARD, 2) : ov_ed_button_at(px[0], py[0], tb, 0, OVE_N), h = a == g_ed.bdown ? a : -1;
                if (h != g_ed.held) { g_ed.held = h; ed_publish(); } }
            return;
        }
        if (g_we.item >= 0) {   // (patch-c3wsel2) a wheel icon follows the finger
            if (got & 1) { g_we.fx = px[0]; g_we.fy = py[0]; int out; g_we.hover = we_place_at(px[0], py[0], W, H, &out); g_we.outside = out; ed_publish(); }
            return;
        }
        if (g_ed.sel < 0 || g_ed.ptr < 0) return;
        if (!g_ed.moved && g_ed.ptr2 < 0) { if (!(got & 1) || hypotf(px[0] - g_ed.x0, py[0] - g_ed.y0) < H * 0.015f) return; g_ed.moved = 1; }   // (c3edpad1) a tap only chooses the control
        if ((got & 1) && g_ed.ptr2 < 0 && ed_wheel_ok_any(g_ed.sel)) { int out; g_we.hover = we_place_at(px[0], py[0], W, H, &out);   // (patch-c3wsel2) the place under the finger lights
            int w = we_wheel_ctl(); float wb[4]; int nb = 0;   // (c3wheeldrag2) the user: the wheel opens only when the key is brought to it, not as soon as one is dragged
            if (w >= 0) { ov_box(&OV_CTLS[w], W, H, wb); float kb[4], rb = fmaxf(wb[2], wb[3]), rn = fmaxf(rb * 2.0f, H * 0.12f); ov_box(&OV_CTLS[g_ed.sel], W, H, kb);   // (c3croce5) the user: a precise point had to be found. A wider area, and the key's own middle counts as the finger does (a key taken by its edge)
                // a key taken from inside that area (a neighbour being moved a little) keeps the narrow one: it does not open the wheel by itself
                if (hypotf(g_ed.x0 - wb[0], g_ed.y0 - wb[1]) < rn) nb = hypotf(px[0] - wb[0], py[0] - wb[1]) < rb * 1.4f;
                else nb = hypotf(px[0] - wb[0], py[0] - wb[1]) < rn || hypotf(kb[0] - wb[0], kb[1] - wb[1]) < rn; }
            // (c3wheeldrag3) the user: a key dragged near the wheel (top right) opened it and could not be placed there. The wheel opens only when the finger
            // stays ON the wheel's own key for 0.4 s; passing by does nothing. Open, it stays open while the finger is over it
            int64_t tn = mono_ns(), t_on = atomic_load(&g_we_ton);
            if (!nb) t_on = 0; else if (!t_on) { t_on = tn; int64_t *q = malloc(sizeof *q); pthread_t th; atomic_store(&g_we_ton, t_on); if (q) { *q = t_on; if (!pthread_create(&th, NULL, we_hold, q)) pthread_detach(th); else free(q); } }
            atomic_store(&g_we_ton, t_on);
            g_we_near = (nb && tn - t_on >= 400000000LL) || (g_we_near && !out); if ((!g_we_near && !g_we_keep) || dm_c3_cross_off()) { g_we_near = 0; g_we.hover = -1; } }   // (c3cross4: off, nothing goes into it)
        if (g_ed.ptr2 >= 0 && got == 3 && g_ed.d0 > 1) { float z = g_ed.s0 * hypotf(px[0] - px[1], py[0] - py[1]) / g_ed.d0, bs = ed_base(g_ed.sel); ed_resize(l, g_ed.sel, dm_is_c3() ? roundf(z * bs * 20) / 20 / bs : z); }
        else if (got & 1) { ed_drag(px[0], py[0], W, H); ed_low_update(l, W, H); }
        else return;
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP || act == AMOTION_EVENT_ACTION_CANCEL) {
        if (id == g_ed.ptr2 && act != AMOTION_EVENT_ACTION_CANCEL) { g_ed.ptr2 = -1; atomic_fetch_add(&g_cust_ver, 1); return; }
        if (id != g_ed.ptr && act != AMOTION_EVENT_ACTION_CANCEL) return;
        if (g_we.item >= 0) {   // (patch-c3wsel2) a wheel icon let go: on a place, it goes there (swapping); out of the disc, back on the pad where the finger is; else nothing
            int it = g_we.item, out, k = we_place_at(x, y, W, H, &out); g_we.item = -1; g_we.hover = -1; g_ed.ptr = g_ed.ptr2 = g_ed.bdown = g_ed.held = -1; g_ed.bar = 0;
            if (act != AMOTION_EVENT_ACTION_CANCEL) {
                if (k >= 0) whl_to(it, k);
                else if (out) {
                    int ks = whl_slot(1, it); if (ks >= 0) atomic_store(&g_whl[1][ks], 0); whl_out(it);
                    float b[4]; ov_box(&OV_LAYOUTS[l][it], W, H, b); float fx, fy;
                    ov_drag_place(x, y, b[2], b[3], W, H, atomic_load(&g_set_grid) ? OVE_GRID_ROWS : 0, &fx, &fy); cust_place(1, l, it, fx, fy);
                    g_ed.sel = it; g_we_keep = 1; g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1);
                    LOG("[c3wheel] editor: %s taken out of the wheel, back on the pad", OV_CTLS[it].name);
                }
                dm_haptics_android_tap();
            }
            ed_push_done(); ed_publish(); return;
        }
        int b = g_ed.bar ? g_ed.bdown : -1, swipe = g_ed.bar && g_ed.head && act != AMOTION_EVENT_ACTION_CANCEL && fabsf(x - g_ed.x0) > tb[2] * 0.10f ? (x < g_ed.x0 ? OVE_NEXT : OVE_PREV) : -1, ctl = !g_ed.bar;   // (c3edpad1) a swipe over the pad's name: the next pad, or the one before if (!g_ed.bar) atomic_fetch_add(&g_cust_ver, 1);
        if (!g_ed.bar && act != AMOTION_EVENT_ACTION_CANCEL && g_ed.sel >= 0 && g_ed.ptr2 < 0 && ed_wheel_ok_any(g_ed.sel)) {   // (patch-c3wsel2) let go on a place of the wheel: it goes there
            int out, k = we_place_at(x, y, W, H, &out);
            if (!atomic_load(&g_we_open) || !g_ed.moved || dm_c3_cross_off()) k = -1;   // (c3wheeldrag4) the user: a key let go near the wheel (top right) went into it and back to its old place: only into the wheel shown open
            else if (k < 0 && !out) {   // (c3croce4) let go on the open wheel but between its places: the first empty one, else the nearest
                for (int q = 0; q < OV_C3_WHEEL_N && k < 0; q++) if (!atomic_load(&g_whl[1][q])) k = q;
                float wg[4], best = 1e9f; ov_c3_wheel_geom(&OV_CTLS[we_wheel_ctl()], W, H, wg);
                if (k < 0) for (int q = 0; q < OV_C3_WHEEL_N; q++) { float a = ov_c3_wheel_angle(q, OV_C3_WHEEL_N), dq = hypotf(x - wg[0] - cosf(a) * wg[2], y - wg[1] - sinf(a) * wg[2]); if (dq < best) { best = dq; k = q; } }
            }
            if (k >= 0) { atomic_store(&g_cust[1][l][g_ed.sel][0], g_ed.ox); atomic_store(&g_cust[1][l][g_ed.sel][1], g_ed.oy); whl_to(g_ed.sel, k); g_ed.sel = -1; g_we_keep = 1; dm_haptics_android_tap(); }   // (its place on the pad as before; c3gone1: gone from the pad, nothing chosen)
        }
        g_we.hover = -1;
        g_ed.ptr = g_ed.ptr2 = g_ed.bdown = g_ed.held = -1; g_ed.bar = g_ed.head = g_ed.moved = 0;
        if (ctl) ed_push_done();
        if (swipe >= 0) ed_do(swipe); else if (b >= 0 && b == at && act != AMOTION_EVENT_ACTION_CANCEL) ed_do(b); else ed_publish();
    }
}

// ---- text entry: the game's software keyboard (nn::swkbd, hle_swkbd.c → front_text_input), as an on-screen keyboard of the overlay ----
// The game thread that asks waits here while the player types; the game is held as by the menu and the last frame is shown with the entry's panel and keys
// (overlay_layout.h ov_kb_*, drawn by gfx_vk_present.c ov_text_panel from dm_text_entry). Touch: tap the keys. Controller: the d-pad moves the highlight,
// A presses it, B erases, + accepts, − cancels. A physical keyboard types (letters, digits, space, punctuation as ASCII), Del erases,
// Enter accepts. Back cancels (the game keeps its initial text). Android's own keyboard is not used: a code-less NativeActivity's content view is no text
// editor, so the system does not show one for it, and asking for one routed the key events to it
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_tx_cv = PTHREAD_COND_INITIALIZER;
static struct { char title[128], text[256]; int n, cap, max, done, ok, sel, shift, ptr; } g_tx;   // n, cap: bytes of UTF-8; max: UTF-16 units, the game's limit
int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) {   // the panel's content (the present thread); 0 when no entry is open
    if (!atomic_load(&g_tx_on)) return 0;
    pthread_mutex_lock(&g_tx_mu);
    snprintf(title, (size_t)tcap, "%s", g_tx.title); snprintf(text, (size_t)xcap, "%s", g_tx.text); *sel = g_tx.sel; *shift = g_tx.shift;
    pthread_mutex_unlock(&g_tx_mu);
    return 1;
}
static void tx_changed(void) { atomic_fetch_add(&g_tx_ver, 1); dm_overlay_redraw(); }
static void tx_add(int c) {   // the caller holds g_tx_mu; a capital ends the shift, as on a phone
    if (!c || g_tx.n >= g_tx.cap || pf_units(g_tx.text) >= g_tx.max) return;
    g_tx.text[g_tx.n++] = (char)c; g_tx.text[g_tx.n] = 0;
    if (c >= 'A' && c <= 'Z') g_tx.shift = 0;
}
static void tx_finish(int ok);
static void tx_press(int i) {   // an on-screen key
    if (i == OVK_OK) { tx_finish(1); return; }
    pthread_mutex_lock(&g_tx_mu);
    if (i == OVK_SHIFT) g_tx.shift = !g_tx.shift;
    else if (i == OVK_SPACE) tx_add(' ');
    else if (i == OVK_DEL) { g_tx.n = (int)pf_chop(g_tx.text, (size_t)g_tx.n); }
    else tx_add(ov_kb_char(i, g_tx.shift));
    pthread_mutex_unlock(&g_tx_mu);
    dm_haptics_android_tap(); tx_changed();
}
static int tx_char(int32_t k, int32_t meta) {   // the ASCII character of a key, 0 for none
    int sh = (meta & AMETA_SHIFT_ON) != 0;
    if (k >= AKEYCODE_A && k <= AKEYCODE_Z) return (sh ^ ((meta & AMETA_CAPS_LOCK_ON) != 0) ? 'A' : 'a') + (k - AKEYCODE_A);
    if (k >= AKEYCODE_0 && k <= AKEYCODE_9) return sh ? ")!@#$%^&*("[k - AKEYCODE_0] : '0' + (k - AKEYCODE_0);
    switch (k) {
    case AKEYCODE_SPACE: return ' ';
    case AKEYCODE_COMMA: return sh ? '<' : ','; case AKEYCODE_PERIOD: return sh ? '>' : '.'; case AKEYCODE_MINUS: return sh ? '_' : '-';
    case AKEYCODE_EQUALS: return sh ? '+' : '='; case AKEYCODE_SLASH: return sh ? '?' : '/'; case AKEYCODE_APOSTROPHE: return sh ? '"' : '\'';
    case AKEYCODE_SEMICOLON: return sh ? ':' : ';'; case AKEYCODE_AT: return '@'; case AKEYCODE_PLUS: return '+'; case AKEYCODE_STAR: return '*'; case AKEYCODE_POUND: return '#';
    case AKEYCODE_LEFT_BRACKET: return sh ? '{' : '['; case AKEYCODE_RIGHT_BRACKET: return sh ? '}' : ']';
    default: return 0;
    }
}
static void tx_finish(int ok) {
    pthread_mutex_lock(&g_tx_mu); g_tx.ok = ok; g_tx.done = 1; pthread_cond_broadcast(&g_tx_cv); pthread_mutex_unlock(&g_tx_mu);
}
static int tx_key(int32_t source, int32_t device, int32_t k, int32_t action, int32_t meta) {   // every key goes to the entry while it is open
    (void)source; (void)device;
    if (action != AKEY_EVENT_ACTION_DOWN) return 1;
    uint64_t bit = key_bit(k);
    if (k == AKEYCODE_ENTER || k == AKEYCODE_NUMPAD_ENTER || bit == DM_BTN_PLUS) { tx_finish(1); return 1; }
    if (k == AKEYCODE_BACK || k == AKEYCODE_ESCAPE || bit == DM_BTN_MINUS) { tx_finish(0); return 1; }
    if (bit == DM_BTN_A) { int s; pthread_mutex_lock(&g_tx_mu); s = g_tx.sel; pthread_mutex_unlock(&g_tx_mu); tx_press(s); return 1; }
    pthread_mutex_lock(&g_tx_mu);
    int dx = bit == DM_BTN_LEFT ? -1 : bit == DM_BTN_RIGHT ? 1 : 0, dy = bit == DM_BTN_UP ? -1 : bit == DM_BTN_DOWN ? 1 : 0;
    if (dx || dy) g_tx.sel = ov_kb_move(g_tx.sel, dx, dy);
    else if (k == AKEYCODE_DEL || bit == DM_BTN_B) { g_tx.n = (int)pf_chop(g_tx.text, (size_t)g_tx.n); }
    else if (bit == DM_BTN_Y) g_tx.shift = !g_tx.shift;
    else tx_add(tx_char(k, meta));
    pthread_mutex_unlock(&g_tx_mu);
    tx_changed();
    return 1;
}
static void tx_touch(const struct dm_front_input *in, float W, float H) {   // a key is pressed when the finger that went down on it lifts there
    int act = in->action, ai = in->action_pointer;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai;
    float p[4]; ov_menu_rect(W, H, p);
    int key = ov_kb_at(in->p[i].x, in->p[i].y, p);
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        pthread_mutex_lock(&g_tx_mu); g_tx.ptr = key; if (key >= 0) g_tx.sel = key; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0) tx_changed();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) {
        int down; pthread_mutex_lock(&g_tx_mu); down = g_tx.ptr; g_tx.ptr = -1; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0 && key == down) tx_press(key);
    }
}
#include "keyboard_android.inc"
static pthread_mutex_t g_keyboard_mu = PTHREAD_MUTEX_INITIALIZER;
static int overlay_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    if (!out || out_cap <= 0) return -1;
    if (!g_host.activity || !dm_front_window()) return -1;   // the adb shell executable, or no window yet: nothing is shown
    pthread_mutex_lock(&g_tx_mu);
    const char *t = title && *title ? title : guide && *guide ? guide : sub && *sub ? sub : TR("Enter text", "输入文本");
    snprintf(g_tx.title, sizeof g_tx.title, "%s", t); pf_trim(g_tx.title);
    g_tx.cap = out_cap - 1 < (int)sizeof g_tx.text - 1 ? out_cap - 1 : (int)sizeof g_tx.text - 1;
    g_tx.n = 0; g_tx.text[0] = 0;
    for (const char *s = initial ? initial : ""; *s;) {   // the initial text without its control characters, whole characters only
        const char *c0 = s; uint32_t c = pf_next(&s); int k = (int)(s - c0);
        if (c < 32 || c == 127) continue;
        if (g_tx.n + k > g_tx.cap) break;
        memcpy(g_tx.text + g_tx.n, c0, (size_t)k); g_tx.n += k;
    }
    g_tx.text[g_tx.n] = 0;
    g_tx.max = max_chars > 0 && max_chars < (int)sizeof g_tx.text - 1 ? max_chars : (int)sizeof g_tx.text - 1;
    g_tx.done = g_tx.ok = 0; g_tx.sel = 11; g_tx.shift = g_tx.n == 0; g_tx.ptr = -1;   // the highlight on q; a capital first, as on a phone
    pthread_mutex_unlock(&g_tx_mu);
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); atomic_store(&g_touch_btn, 0);   // nothing stays pressed in the game
    atomic_store(&g_tx_on, 1); hold_sync(); tx_changed();
    LOG("[text] entry open: \"%s\" (at most %d characters)", g_tx.title, g_tx.max);
    pthread_mutex_lock(&g_tx_mu);
    while (!g_tx.done) pthread_cond_wait(&g_tx_cv, &g_tx_mu);
    int ok = g_tx.ok; if (ok) snprintf(out, (size_t)out_cap, "%s", g_tx.text);
    pthread_mutex_unlock(&g_tx_mu);
    atomic_store(&g_tx_on, 0); hold_sync(); dm_overlay_redraw();
    LOG("[text] entry %s", ok ? "accepted" : "cancelled");
    return ok;
}

int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    if (pthread_mutex_trylock(&g_keyboard_mu)) { LOG("[text] request cancelled: another keyboard request is active"); return 0; }
    int result = android_text_input(title, sub, guide, initial, max_chars, out, out_cap);
    if (result == -2) result = overlay_text_input(title, sub, guide, initial, max_chars, out, out_cap);
    pthread_mutex_unlock(&g_keyboard_mu);
    return result;
}

__attribute__((weak)) void dm_picture_rect(float r[4]);   // gfx_vk_present.c
// Stick area half screen (issue #589): a touch that went down on no control is the stick of its half of the window, while the gamepad shows (not with it
// hidden or a touch-only game's DM_TOUCH start: those touches stay the game's), the player has not hidden that stick, and no other finger holds it (a second
// finger on the same half stays the game's touch screen). With the gamepad in the band under the picture (ov_band), the picture keeps its touches
static int zone_stick(int id, float x, float y, float W, float H) {
    if (!atomic_load(&g_set_zone) || dm_overlay_visible() != 1 || atomic_load(&g_edit)) return -1;
    float y0, bh; if (ov_band(W, H, &y0, &bh) && y < y0) return -1;
    int kind = x < W / 2 ? OV_STICK_L : OV_STICK_R;
    for (int i = 0; i < OV_N; i++) {
        if (OV_CTLS[i].kind != kind || ov_off(&OV_CTLS[i])) continue;
        for (int j = 0; j < 32; j++) if (j != id && g_ptr_ctl[j] == i + 1) return -1;
        return i;
    }
    return -1;
}
// Finger look (DM_TLOOK=1): the finger emulates the gyroscope. A finger that goes down on no control, or on the fire button (R / ZR), turns the game's six-axis sensor as
// the device would turn (the game's own motion aiming, which works), so the angle turned is the distance the finger moved: drag right = look right, drag up = look up.
// DM_TLOOK_SENS (1 = default, 2 = twice as fast), DM_TLOOK_INVX=1 / DM_TLOOK_INVY=1 flip a direction. Hide the right stick in the pause menu's editor so its circle does
// not take the finger. Nothing changes with DM_TLOOK unset. The turn is added to the real gyroscope's samples (motion_feed).
static int g_tl_on = -1; static float g_tl_sens = 1; static int g_tl_invx, g_tl_invy;
static uint8_t g_tl_live[32]; static float g_tl_px[32], g_tl_py[32]; static int64_t g_tl_pt[32];
static _Atomic int64_t g_tl_last;   // when a finger last moved the view
// (patch-c3look1) The turn by DISTANCE, not speed: until c3run10 each touch event set an angular velocity (its px/ms, timed when the event was handled, so it jumped about)
// that was held 60 ms after the last event: the view slid on after the finger stopped and a fast turn stuttered. Now each event adds the angle its movement is worth
// (g_tl_k rev per pixel: 0.0004 x DM_TLOOK_SENS, the same feel as before) to g_tl_pend, and every sample fed to the six-axis sensor takes a share of it as an angular
// velocity over that sample's own time step, the one hle_hid.c mo_set integrates with: the game (Crysis 3 reads the attitude, GetSixAxisSensorState + GetQuaternion,
// main+0xee8870) gets exactly the turn the finger made, nothing more once it stops. The share: 1 - exp(-dt / DM_TLOOK_SMOOTH_MS) (default 8 ms; 0 = all at once), at most
// DM_TLOOK_MAXREV rev/s (default 8; what does not fit stays for the next samples)
static pthread_mutex_t g_tl_mu = PTHREAD_MUTEX_INITIALIZER;
static double g_tl_pend[2];   // rev still to turn: [0] about the screen's x axis (look up / down), [1] about the vertical (look left / right)
static double g_tl_k = 0.0004, g_tl_tau = 0.008, g_tl_maxrev = 8;
static double g_tl_sy = 1;   // (patch-c3yaw2) DM_TLOOK_SENS_Y: the vertical look's own factor on top of DM_TLOOK_SENS (1 = same as the horizontal)
static int c3_dlook(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_DLOOK"); on = !(e && !atoi(e)); if (!on) LOG("[c3dlook] off (DM_C3_DLOOK=0): the finger works through the gyroscope"); } return on; }   // always on, no row; env.txt's DM_C3_DLOOK=0 for a phone where it does not work
static void tl_take(double dt, double *wx, double *wy) {   // the turn for a sample of dt s, as angular velocities (rev/s); 0 when nothing is left
    *wx = *wy = 0; { void dm_c3_dlook_tick(int); dm_c3_dlook_tick(c3_dlook()); } if (dt <= 0) return;   // (c3dlook1)
    pthread_mutex_lock(&g_tl_mu);
    double f = g_tl_tau > 0 ? 1 - exp(-dt / g_tl_tau) : 1;
    for (int a = 0; a < 2; a++) {
        double p = g_tl_pend[a]; if (fabs(p) < 1e-7) { g_tl_pend[a] = 0; continue; }
        double take = fabs(p) < 2e-4 ? p : p * f, w = take / dt;   // the last crumbs (under 0.07 degrees) at once
        if (w > g_tl_maxrev) w = g_tl_maxrev; else if (w < -g_tl_maxrev) w = -g_tl_maxrev;
        g_tl_pend[a] -= w * dt; *(a ? wy : wx) = w;
    }
    pthread_mutex_unlock(&g_tl_mu);
}
// The host fuses the gyroscope with the acceleration's gravity (hle_hid.c mo_set), so a turn that only the gyroscope knows is pulled back toward the accelerometer's
// attitude, about once a second: the view re-centred itself. The finger's turn is kept as a rotation (g_tl_q) and the acceleration rotated with it, so both agree.
static double g_tl_q[4] = {1, 0, 0, 0};
static void tl_step(double wx, double wy, double dt) {   // the device turns by (wx, wy, 0) rev/s about its own axes for dt seconds
    double h = 3.14159265358979 * dt, a = wx * h, b = wy * h, *q = g_tl_q;
    double n[4] = {q[0] - q[1] * a - q[2] * b, q[1] + q[0] * a - q[3] * b, q[2] + q[3] * a + q[0] * b, q[3] + q[1] * b - q[2] * a};
    double m = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] + n[3] * n[3]); if (m < 1e-9) return;
    for (int i = 0; i < 4; i++) q[i] = n[i] / m;
}
static void tl_acc(const float in[3], float out[3]) {   // the vector in the turned device's frame: the conjugate of q rotates it
    const double *q = g_tl_q; double w = q[0], x = -q[1], y = -q[2], z = -q[3], v0 = in[0], v1 = in[1], v2 = in[2];
    double tx = 2 * (y * v2 - z * v1), ty = 2 * (z * v0 - x * v2), tz = 2 * (x * v1 - y * v0);
    out[0] = (float)(v0 + w * tx + (y * tz - z * ty)); out[1] = (float)(v1 + w * ty + (z * tx - x * tz)); out[2] = (float)(v2 + w * tz + (x * ty - y * tx));
}
static void tl_gyro(const float acc[3], double wx, double wy, float g[3]) {   // the finger's turn as an angular velocity: up/down about the screen's x axis, left/right about the
    double m = sqrt((double)acc[0] * acc[0] + (double)acc[1] * acc[1] + (double)acc[2] * acc[2]);   // vertical (gravity's axis, so it never changes the acceleration; held upright = the screen's y axis)
    double dx = 0, dy = -1, dz = 0; if (m > 0.5) { dx = acc[0] / m; dy = acc[1] / m; dz = acc[2] / m; }
    g[0] = (float)(wx - wy * dx); g[1] = (float)(-wy * dy); g[2] = (float)(-wy * dz);
}
static void *tl_feed_thread(void *a) {   // with the pause menu's Motion aiming off the gyroscope feeds nothing: the finger's turn goes to the six-axis sensor from here, 200 Hz
    (void)a; int active = 0; int64_t fed = 0;   // fed: the time of the last sample given to the host (its integration step is the time since then, at most 50 ms)
    for (;;) {
        usleep(5000);
        if (atomic_load(&g_motion_on)) { active = 0; continue; }   // motion_feed adds the finger's turn to the real gyroscope
        if (atomic_load(&g_menu)) continue;
        int64_t now = mono_ns(); double dt = fed ? (double)(now - fed) / 1e9 : 0; if (dt > 0.05) dt = 0.05;
        double wx, wy; tl_take(dt, &wx, &wy); int moving = wx != 0 || wy != 0;
        if (!moving && !active && fed) continue;
        const float up[3] = {0, -1, 0};   // held upright: gravity toward the bottom edge
        float acc[3], gy[3]; if (moving) tl_step(wx, 0, dt); tl_acc(up, acc); tl_gyro(acc, wx, wy, gy);   // only the pitch turns the acceleration
        dm_motion_set(acc, gy, now); fed = now; active = moving;
    }
    return NULL;
}
static int tl_on(void) {
    if (g_tl_on < 0) {
        const char *e = getenv("DM_TLOOK"); g_tl_on = e && atoi(e) ? 1 : 0;
        e = getenv("DM_TLOOK_SENS"); if (e && atof(e) > 0) g_tl_sens = (float)atof(e);
        e = getenv("DM_TLOOK_INVX"); g_tl_invx = e && atoi(e) ? 1 : 0;
        e = getenv("DM_TLOOK_INVY"); g_tl_invy = e && atoi(e) ? 1 : 0;
        g_tl_k = 0.0004 * g_tl_sens;   // (patch-c3look1)
        e = getenv("DM_TLOOK_SENS_Y"); if (e && atof(e) > 0) g_tl_sy = atof(e);
        e = getenv("DM_TLOOK_SMOOTH_MS"); if (e && atof(e) >= 0) g_tl_tau = atof(e) / 1000;
        e = getenv("DM_TLOOK_MAXREV"); if (e && atof(e) > 0) g_tl_maxrev = atof(e);
        if (g_tl_on) { pthread_t t; if (!pthread_create(&t, NULL, tl_feed_thread, NULL)) pthread_detach(t); }
        if (g_tl_on) LOG("[tlook] finger look on (by distance: %.5f rev a pixel, smoothing %.0f ms, at most %.1f rev/s), sensitivity %.2f%s%s", g_tl_k, g_tl_tau * 1000, g_tl_maxrev, g_tl_sens, g_tl_invx ? ", x inverted" : "", g_tl_invy ? ", y inverted" : "");
    }
    return g_tl_on;
}
static void tl_add(int id, float x, float y, float *ax, float *ay) {   // this pointer's movement since its last event, in pixels (patch-c3look1: a distance, not a speed)
    int64_t now = mono_ns();
    if (g_tl_live[id]) { *ax += x - g_tl_px[id]; *ay += y - g_tl_py[id]; }
    g_tl_live[id] = 1; g_tl_px[id] = x; g_tl_py[id] = y; g_tl_pt[id] = now;
}
// patch-c3run10 (NxBridge, trucchi per Crysis): DM_C3_ZL_TOGGLE=1 la mira (ZL) e' un interruttore (un tocco entra, un tocco esce; la corsa la toglie);
// DM_C3_DTAP_JUMP=1 un doppio tocco veloce nella zona libera della visuale (meta' destra, fuori dai tasti) tiene premuto B (salto) finche' il secondo tocco resta giu'
// nx2arm-c3 (test, DM_C3_JCSWIPE=0 turns it off): on the game's pad the jump button (B) also crouches: a swipe down crouches (A held while the finger stays), a touch held
// DM_C3_JC_MS (default 100) is the jump held as before, a tap shorter than that is a short jump press. 0 = undecided, 1 = jump, 2 = crouch
static int8_t g_jc[32];
// nx2arm-c3 (test, DM_C3_ZLSWIPE=0 turns it off): on the game's pad the aim button (ZL) also does the wheel's actions: a swipe up/right/down/left picks the wheel's
// place in that direction (as the wheel does) and does it; a touch held DM_C3_JC_MS is the aim held as before, a shorter tap a short aim press. 0 undecided, 1 aim, 2 swiped
static int8_t g_zs[32];
// (c3miramuovi1) the user: the aim is held with the thumb that moves, so aiming stood still. The finger that holds the aim (the held aim only, a key in the left half) and slides
// DM_C3_AIM_MOVE_AT of the height (0.03, about 2 mm) from where it went down is the left stick too, its middle there; a finger on the stick itself comes first. DM_C3_AIM_MOVE=0 off
static int8_t g_zm[32];
static float c3_aim_move(void) { static float v = -1; if (v < 0) { const char *e = getenv("DM_C3_AIM_MOVE"), *a = getenv("DM_C3_AIM_MOVE_AT"); v = e && !strcmp(e, "0") ? 0.f : a && atof(a) > 0.005 && atof(a) < 0.3 ? (float)atof(a) : 0.03f; } return v; }
// nx2arm-c3 (c3zr1, DM_C3_ZRSWIPE=0 off): firing (ZR) on the game's pad: the finger pushed up from where it went down turns the aim on, a signal grows above the button
// (dm_c3_zr: progress 0..1); at 1 the aim is on (the switch mode: latched on; else ZL held while the finger stays)
static int8_t g_zr_on[32]; static _Atomic int g_zr_prog;
static int c3_zrswipe(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_ZRSWIPE"); v = e && !strcmp(e, "1"); } return v; }   // (c3swipe3) off unless DM_C3_ZRSWIPE=1: the finger firing already moves up to look
int dm_c3_zr(int *pct) { *pct = atomic_load(&g_zr_prog); return *pct > 20; }
float dm_c3_zr_r(void) { static float v = 0; if (v <= 0) { const char *e = getenv("DM_C3_ZRSW_R"); v = e && atof(e) > 0.5 ? (float)atof(e) : 1.5f; } return v; }   // (c3zrsw2) the slide's ring, in the fire button's radii
static int zr_hold(void) { for (int i = 0; i < 32; i++) if (g_zr_on[i]) return 1; return 0; }   // (c3zrsw2) a finger is holding the aim by sliding out of the ring
// nx2arm-c3 (c3popswipe1, DM_C3_POPSWIPE=0 off): a finger already down (the view's) that slides over the pop-up hand does its action at once
static int8_t g_ps[32];
// (c3presa2) the user: turning with his back to an enemy he grabbed it: the hand had come up under the finger that was turning the view, and that was taken for a swipe over it (log 111156: 3 ms after the prompt). A swipe counts
// only for a finger that was seen off the hand for 0.15 s while the hand was there, and then came over it
static int64_t g_ps_out[32];
static int c3_popswipe_ok(int id, int there, int over, int64_t now) {
    if (!there) { g_ps_out[id] = 0; return 0; }
    if (!over) { if (!g_ps_out[id]) g_ps_out[id] = now; return 0; }
    return g_ps_out[id] && now - g_ps_out[id] >= 150000000;
}
static int c3_popswipe(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_POPSWIPE"); v = !(e && !strcmp(e, "0")); } return v; }
int dm_c3_det_now(void) __attribute__((weak));   // (c3det1) loader.c: the detonator in hand
static int c3_det(void) { return dm_c3_det_now && dm_c3_det_now() == 1; }
void dm_c3_det_press(int zr) __attribute__((weak));   // (c3det3) loader.c
static void c3_det_keys(uint64_t bits) { if (dm_c3_det_press && (bits & (DM_BTN_ZR | DM_BTN_ZL)) && dm_c3_ctx_mask() == ~0u) dm_c3_det_press((bits & DM_BTN_ZL) == 0); }
static volatile int g_zl_latched;   // the aim switch's state (DM_C3_ZL_TOGGLE / the Crysis tab); a short tap on the aim button flips it
static _Atomic int64_t g_zl_t0; static _Atomic int g_zl_sel = -1;   // the finger on the aim button: since when, and the place it swiped to (-1 none); gfx_vk_present.c draws the hints (dm_c3_zl)
int dm_c3_zl_on(void); int dm_c3_zl_on(void) { return g_zl_latched && dm_c3_sw(C3SW_ZL); }   // (c3cerchio1) the aim switch on
int dm_c3_zl(int *sel) { *sel = -1; return 0; }   // (c3mirino4) no swipe on the aim button, so no hints round it
static int c3_zlswipe(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_ZLSWIPE"); v = !(e && !strcmp(e, "0")); } return v; }
static int c3_jcswipe(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_JCSWIPE"); v = !(e && !strcmp(e, "0")); } return v && !dm_c3_sw(C3SW_JCOFF); }   // (c3jcs1) the menu row Jump / crouch swipe turns it off live
int dm_c3_r3left(float W, float H, float out[3]) {   // (c3giro1) the bow's R3 key: above and right of the left stick (DM_C3_R3_DX / DM_C3_R3_DY, stick radii), the size of a face button
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_R3_LEFT"); on = e && atoi(e); }   // (c3giro3) off unless DM_C3_R3_LEFT=1: the bow's R3 is our own R3 key, lit
    int dm_c3_r3bow(void) __attribute__((weak)); if (!on || !dm_c3_r3bow || !dm_c3_r3bow() || atomic_load(&g_edit)) return 0;
    static float dx = 1e9f, dy; if (dx > 1e8f) { const char *e = getenv("DM_C3_R3_DX"); dx = e ? (float)atof(e) : -0.3f; e = getenv("DM_C3_R3_DY"); dy = e ? (float)atof(e) : -1.7f; }
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_STICK_L) { float b[4]; ov_box(&OV_CTLS[i], W, H, b); out[0] = b[0] + dx * b[2]; out[1] = b[1] + dy * b[2]; out[2] = b[2] * 0.36f; return 1; }
    return 0;
}
int dm_c3_jcswipe_on(void) { return dm_is_c3() && c3_jcswipe() && atomic_load(&g_cset) == 0; }
int dm_c3_jcts(void) { return dm_c3_jcswipe_on() && dm_c3_sw(C3SW_JCTS); }   // (c3jcs2) the old TAP / SWIPE look of the jump key (the swipe on)   // (c3giro1) gfx_vk_present.c draws the jump button as arrows
static int g_c3_zltog = -1, g_c3_dtap = -1, g_jump_id = -1; static int64_t g_dt_down[32], g_tap_up_t; static float g_tap_x, g_tap_y;
static int c3_opt(int *v, const char *name) { if (*v < 0) { const char *e = getenv(name); *v = e && atoi(e) ? 1 : 0; if (*v) LOG("[c3] %s on", name); } return *v; }
// patch-c3hint6 (NxBridge): when the game asks to HOLD a button (raccogli un'arma, salta il filmato) a tap holds it for DM_C3_HOLD_MS (default 1500):
// the button goes through player 1's controller path, which hle_hid.c ORs with the touch buttons, and a timer thread lets it go (not with a controller in use)
// (patch-c3act1) the buttons the patch itself holds on player 1's controller path (auto-hold, the action buttons), set and cleared bit by bit
// (c3mano2) Several timers may hold one key at a time (the hand's press, a tap kept long enough, "hold Y"): each had its own end and let the key go for all of them. A key held for a time now has the
// latest of the ends, and only that one lets it go. The lock keeps the last word on the pad the last change's too
static _Atomic uint64_t g_c3_pad; static pthread_mutex_t g_c3_pad_mu = PTHREAD_MUTEX_INITIALIZER; static int64_t g_c3_pad_end[32], g_c3_pad_from[32];
static void c3_pad_put(uint64_t set, uint64_t clr, int64_t end) {   // (with the lock) end: the held keys' time to go; 0: until c3_pad_clear, whatever timer ends meanwhile
    int64_t now = mono_ns(); if (!end) end = INT64_MAX; uint64_t was = atomic_load(&g_c3_pad), v = (was | set) & ~clr;
    for (int i = 0; i < 32; i++) { uint64_t b = 1ull << i; if (clr & b) g_c3_pad_end[i] = 0; else if (set & b) { if (!(was & b)) { g_c3_pad_from[i] = now; g_c3_pad_end[i] = 0; } if (end > g_c3_pad_end[i]) g_c3_pad_end[i] = end; } }
    atomic_store(&g_c3_pad, v); dm_pad_set_player(0, v, 0, 0, 0, 0);
}
static void c3_pad_or(uint64_t b) { pthread_mutex_lock(&g_c3_pad_mu); c3_pad_put(b, 0, 0); pthread_mutex_unlock(&g_c3_pad_mu); }
static void c3_pad_clear(uint64_t b) { pthread_mutex_lock(&g_c3_pad_mu); c3_pad_put(0, b, 0); pthread_mutex_unlock(&g_c3_pad_mu); }   // at once, whatever holds it
static void c3_pad_hold(uint64_t b, unsigned ms) { pthread_mutex_lock(&g_c3_pad_mu); c3_pad_put(b, 0, mono_ns() + (int64_t)ms * 1000000); pthread_mutex_unlock(&g_c3_pad_mu); }
static void c3_pad_due(uint64_t b) {   // a hold's time is over: the keys nothing holds longer are let go
    pthread_mutex_lock(&g_c3_pad_mu); int64_t now = mono_ns(); uint64_t clr = 0;
    for (int i = 0; i < 32; i++) if ((b >> i & 1) && g_c3_pad_end[i] && now + 2000000 >= g_c3_pad_end[i]) clr |= 1ull << i;
    if (clr) c3_pad_put(0, clr, 0); pthread_mutex_unlock(&g_c3_pad_mu);
}
static int c3_pad_old(uint64_t b, int ms) {   // one of these keys has been held for longer than that
    pthread_mutex_lock(&g_c3_pad_mu); int64_t now = mono_ns(); int r = 0; uint64_t v = atomic_load(&g_c3_pad);
    for (int i = 0; i < 32; i++) if ((b & v) >> i & 1 && now - g_c3_pad_from[i] > (int64_t)ms * 1000000) r = 1;
    pthread_mutex_unlock(&g_c3_pad_mu); return r;
}
static _Atomic uint32_t g_ah_gen;
static int c3_hold_ms(void) { static int ms = -1; if (ms < 0) { const char *e = getenv("DM_C3_HOLD_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 1500; } return ms; }
typedef struct { uint32_t gen, bits; int again; } c3_ah;
static void *c3_ah_thread(void *a) { c3_ah h = *(c3_ah *)a; free(a);
    if (h.again) { usleep(80000); if (atomic_load(&g_ah_gen) != h.gen) return NULL; c3_pad_hold(h.bits, (unsigned)c3_hold_ms()); }
    usleep((useconds_t)c3_hold_ms() * 1000); c3_pad_due(h.bits); return NULL; }
static void c3_autohold(uint32_t bits) {
    int again = c3_pad_old(bits, 60);   // (c3occhio3) already held (a second tap inside the hold): let go and press again, else the game sees one long press and never toggles. (c3mano2) not by this same touch
    if (again) c3_pad_clear(bits); else c3_pad_hold(bits, (unsigned)c3_hold_ms());   // (c3tocco1) the 80 ms in between pass on the timer's thread: here they held up every touch
    uint32_t gen = atomic_fetch_add(&g_ah_gen, 1) + 1;
    LOG("[c3hint] buttons %#x held for %d ms", bits, c3_hold_ms());
    c3_ah *h = malloc(sizeof *h); if (h) *h = (c3_ah){gen, bits, again};
    pthread_t t; if (!h || pthread_create(&t, NULL, c3_ah_thread, h)) { free(h); c3_pad_clear(bits); } else pthread_detach(t);
}
// (patch-c3act1) the action buttons: GRANATA = X twice (the game's double tap), NANOVISIONE = Up held (auto-hold), MENU ARMA = Minus kept held, let go by
// touching it (or −) again, or when the weapon menu closes
// g_c3_mac_t: when each was last touched; g_c3_wm: the weapon menu's − held by the patch (declared with c3_cur_set)
static void *c3_gren_thread(void *a) {
    (void)a; for (int k = 0; k < 2; k++) { c3_pad_or(DM_BTN_X); usleep(70000); c3_pad_clear(DM_BTN_X); usleep(70000); }
    return NULL;
}
static void *c3_pulse_thread(void *a) { uintptr_t v = (uintptr_t)a; usleep((useconds_t)(v >> 32) * 1000); c3_pad_due(v & 0xffffffffu); return NULL; }
void dm_c3_press(uint32_t bits, unsigned ms);
static void c3_pulse(uint32_t bits, unsigned ms) { void dm_c3_hint_done(uint32_t); dm_c3_hint_done(bits); c3_det_keys(bits); c3_pad_hold(bits, ms); pthread_t t; if (pthread_create(&t, NULL, c3_pulse_thread, (void *)((uintptr_t)ms << 32 | bits))) c3_pad_clear(bits); else pthread_detach(t); }   // (patch-c3act2)
// (c3tocco1) the visor opens and closes as Up is let go (the game: main+0x178b52c), and our press lasted 200 ms however short the touch: the visor came a fifth of a second late. Now the press lasts until the
// game has read it at two moments (it reads the pad once a frame), 35 ms at least and 200 at most: about 50 ms. DM_C3_UP_MS=200: as before
// (c3sepa1) The visor and the nanovision are one key for the game: Up let go soon is the visor, held 0.3 s the nanovision. Two touches close together mixed them: the nanovision's second touch cut the first
// one's hold short (the visor opened), and a visor's touch during that hold (1.5 s) was lost. Now they are two keys: every touch waits its turn, each press is whole, and between two Up is let go long
// enough for the game to see it. The nanovision touched again while it is being switched is one touch
enum { UP_VISOR = 1, UP_NIGHT };
static pthread_mutex_t g_up_mu = PTHREAD_MUTEX_INITIALIZER; static int g_up_q[3], g_up_n;   // [0] is being played
static void c3_up_moments(int want, int64_t least, int64_t most) {   // until the game has read the pad at that many moments (several reads together are one)
    int64_t t0 = mono_ns(), last = 0, now; uint64_t s = dm_input_samples(), v; int seen = 0;
    while ((now = mono_ns()) - t0 < most && !(seen >= want && now - t0 >= least)) { if ((v = dm_input_samples()) != s) { s = v; if (!last || now - last > 12000000) { seen++; last = now; } } usleep(1000); }
}
static void *c3_up_thread(void *a) {
    int64_t vis = (int64_t)(intptr_t)a * 1000000;
    for (;;) {
        pthread_mutex_lock(&g_up_mu); int k = g_up_n ? g_up_q[0] : 0; pthread_mutex_unlock(&g_up_mu); if (!k) return NULL;
        c3_pad_or(DM_BTN_UP);
        if (k == UP_NIGHT) c3_up_moments(2, 500000000, 800000000); else if (vis) usleep((useconds_t)(vis / 1000)); else c3_up_moments(2, 35000000, 200000000);
        c3_pad_clear(DM_BTN_UP); c3_up_moments(2, 60000000, 200000000);
        pthread_mutex_lock(&g_up_mu); g_up_n--; memmove(g_up_q, g_up_q + 1, sizeof g_up_q - sizeof *g_up_q); int more = g_up_n; pthread_mutex_unlock(&g_up_mu); if (!more) return NULL;
    }
}
static void c3_up_ask(int k) {
    static int ms = -1; if (ms < 0) { const char *e = getenv("DM_C3_UP_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 0; }
    void dm_c3_hint_done(uint32_t); dm_c3_hint_done(DM_BTN_UP); int start = 0; pthread_mutex_lock(&g_up_mu);
    if (g_up_n < 3 && !(k == UP_NIGHT && g_up_n && g_up_q[g_up_n - 1] == UP_NIGHT)) { g_up_q[g_up_n++] = k; start = g_up_n == 1; } pthread_mutex_unlock(&g_up_mu);
    if (start) { pthread_t t; if (pthread_create(&t, NULL, c3_up_thread, (void *)(intptr_t)ms)) { pthread_mutex_lock(&g_up_mu); g_up_n = 0; pthread_mutex_unlock(&g_up_mu); } else pthread_detach(t); }
}
static void c3_visor_tap(void) { c3_up_ask(UP_VISOR); }
// (c3pc1) the PC commands of loader.c, for the touch keys only
int dm_c3_pc_night(void) __attribute__((weak));
static void c3_night_tap(void) {   // twice within 0.35 s is one touch: it went on and off
    static int64_t last; int64_t now = mono_ns(); if (now - last < 350000000) return; last = now;
    void dm_c3_hint_done(uint32_t); if (dm_c3_pc_night && dm_c3_ctx_mask() == ~0u && dm_c3_pc_night()) dm_c3_hint_done(DM_BTN_UP); else c3_up_ask(UP_NIGHT);
}
int dm_c3_pc_key(int which) __attribute__((weak)); void dm_c3_pc_off(void) __attribute__((weak));
static int c3_pc_ask(uint32_t b) {   // (c3pc4) one of the cross's Down, Right, Left, in play: 1 its command is on the way
    int k = b == DM_BTN_DOWN ? 1 : b == DM_BTN_RIGHT ? 2 : b == DM_BTN_LEFT ? 3 : 0, dm_c3_car_pad(void);
    if (!k || !dm_c3_pc_key || !dm_is_c3() || atomic_load(&g_pads) || dm_c3_ctx_mask() != ~0u || dm_c3_car_pad() || !dm_c3_pc_key(k)) return 0;
    void dm_c3_hint_done(uint32_t); dm_c3_hint_done(b); return 1;
}
int dm_c3_lesson(int key) __attribute__((weak));
static uint64_t c3_pc_arrows(uint64_t btn) {   // the pad's own ones: at the touch; the game does not get them as a controller's while the finger is down
    static uint64_t was, out; uint64_t a = btn & (DM_BTN_LEFT | DM_BTN_RIGHT | DM_BTN_DOWN), dn = a & ~was; was = a; out &= a;
    if (dn && !(dn & (dn - 1)) && dn == a && c3_pc_ask((uint32_t)dn)) { uint32_t dm_c3_hint_pressed(uint32_t); (void)dm_c3_hint_pressed((uint32_t)dn); out |= dn; dm_haptics_android_tap(); }
    else if (dn && !(dn & (dn - 1)) && dn == a && dm_c3_lesson && dm_is_c3() && !atomic_load(&g_pads) && dm_c3_ctx_mask() == ~0u && !dm_c3_car_pad() && dm_c3_lesson(__builtin_ctzll(dn))) {   // (c3lezione1) a lesson: the key itself, long enough for the game (0.15 s) however short the touch
        uint32_t dm_c3_hint_pressed(uint32_t); (void)dm_c3_hint_pressed((uint32_t)dn); out |= dn; dm_haptics_android_tap(); c3_pulse((uint32_t)dn, 250); static int n; if (n++ < 60) LOG("[c3lezione] the key itself, bit %d", (int)__builtin_ctzll(dn)); }
    return btn & ~out;
}
int dm_c3_pc_xwait(void) __attribute__((weak));
static int c3_x_waits(void) { return dm_c3_pc_xwait && dm_is_c3() && !atomic_load(&g_pads) && dm_c3_ctx_mask() == ~0u && !dm_c3_car_pad() && dm_c3_pc_xwait(); }
static uint64_t c3_pc_weapon(uint64_t btn) {   // (c3tocco2) the weapon key while the bow is still coming up: loader.c presses it as soon as the game takes it
    static uint64_t was; static int out; uint64_t x = btn & DM_BTN_X; int dn = x && !was; was = x; if (!x) out = 0;
    if (dn && (out = c3_x_waits())) { uint32_t dm_c3_hint_pressed(uint32_t); (void)dm_c3_hint_pressed(DM_BTN_X); dm_haptics_android_tap(); }
    return out ? btn & ~(uint64_t)DM_BTN_X : btn;
}
void dm_c3_press(uint32_t bits, unsigned ms) { c3_pulse(bits, ms); }   // (patch-c3aa1) loader.c: the automatic armour presses L
// (patch-c3icon5) the game's "use" (grab an object or a person) wants Y held 0.3 s (Libs/Config/defaultProfile.xml: nxpad nx_y onHold, holdTriggerDelay 0.3):
// a quick tap on the USA / AFFERRA pop-up was too short. The pop-up now keeps its button held DM_C3_POP_HOLD_MS (default 450) however short the touch
static unsigned c3_pop_hold_ms(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_POP_HOLD_MS"); v = e && atoi(e) >= 0 ? atoi(e) : 450; } return (unsigned)v; }
// (patch-c3icon5) the prompts show our icons only for the touch pad: with a controller attached and used, the game's own (loader.c c3_icon_for)
int dm_c3_touch_ui(void) { return !atomic_load(&g_pads); }
// (patch-c3skin3) the left stick runs (pushed all the way forward = L3 held, g_run below): the theme's "run" sprite (its ring in the L3 blue) is drawn
static _Atomic int g_c3_run;
int dm_c3_running(void) { return atomic_load(&g_c3_run); }
static int c3_up_tap(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_UP_TAP"); v = e ? atoi(e) != 0 : 1; } return v; }
static _Atomic int64_t g_c3_wm_ton, g_c3_wm_toff;   // (c3wmtap1) when − was taken and let go by MENU ARMA
static int64_t g_c3_wm_min_ns = 700000000LL;
static void *c3_wm_late_off(void *a) {   // let go once − has been held long enough
    int64_t at = (int64_t)(intptr_t)a; int64_t w = at - mono_ns(); if (w > 0) usleep((useconds_t)(w / 1000));
    if (atomic_load(&g_c3_wm) && atomic_load(&g_c3_wm_ton) <= at - g_c3_wm_min_ns + 1000000LL) { void c3_wm_set_now(int); c3_wm_set_now(0); }   // (taken again meanwhile: its own wait)
    return NULL;
}
void c3_wm_set_now(int on); int dm_c3_pc_wm(int open) __attribute__((weak)); static _Atomic int g_wm_cmd;   // (c3menuarmi1) 1: opened by the PC's command, - is not held
static void c3_wm_set(int on) {
    // (c3wmtap1) the user: touching the wheel again with the weapon menu open opened the suit's menu. A short press of − is the suit's menu in the game, and two
    // quick touches made one: − taken and let go within a moment. Now − is held at least 0.7 s (a let go sooner waits for it), and taken again only 0.5 s after it
    // was let go. DM_C3_WM_MIN_MS / DM_C3_WM_GAP_MS change the two times.
    static int mn = -1, gp = -1; if (mn < 0) { const char *e = getenv("DM_C3_WM_MIN_MS"); mn = e && atoi(e) >= 0 ? atoi(e) : 700; e = getenv("DM_C3_WM_GAP_MS"); gp = e && atoi(e) >= 0 ? atoi(e) : 500; g_c3_wm_min_ns = (int64_t)mn * 1000000; }
    int64_t now = mono_ns();
    if (on && !atomic_load(&g_c3_wm) && now - atomic_load(&g_c3_wm_toff) < (int64_t)(dm_c3_pc_wm && gp > 300 && !atomic_load(&g_pads) ? 300 : gp) * 1000000) { LOG("[c3act] MENU ARMA: touched again too soon after − was let go, left alone"); return; }
    if (!on && atomic_load(&g_c3_wm) && !atomic_load(&g_wm_cmd) && now - atomic_load(&g_c3_wm_ton) < (int64_t)mn * 1000000) {
        pthread_t t; if (!pthread_create(&t, NULL, c3_wm_late_off, (void *)(intptr_t)(atomic_load(&g_c3_wm_ton) + (int64_t)mn * 1000000))) pthread_detach(t);
        LOG("[c3act] MENU ARMA: let go in a moment (− held %d ms at least: a short − is the suit's menu)", mn); return; }
    c3_wm_set_now(on);
}
static void *c3_wm_check(void *a) {   // (c3menuarmi1) the command did nothing (0.5 s and no menu): - held, as before
    int64_t t = (int64_t)(intptr_t)a; int dm_c3_ctx_set(void); usleep(500000);
    if (atomic_load(&g_c3_wm) && atomic_load(&g_c3_wm_ton) == t && dm_c3_ctx_set() != 2 && !atomic_load(&g_menu) && atomic_exchange(&g_wm_cmd, 0)) { atomic_store(&g_c3_wm_ton, mono_ns()); c3_pad_or(DM_BTN_MINUS); LOG("[c3act] MENU ARMA: no menu from the command, − held"); }
    return NULL;
}
void c3_wm_set_now(int on) {
    if (atomic_exchange(&g_c3_wm, on) == on) return;
    atomic_store(on ? &g_c3_wm_ton : &g_c3_wm_toff, mono_ns());
    atomic_store(&g_c3_wm_seen, 0);   // (patch-c3act3) closed by touching MENU ARMA again left it set: the next touch let − go at once
    int cmd = 0, dm_c3_ctx_set(void);
    if (on) {
        cmd = dm_c3_pc_wm && !atomic_load(&g_pads) && dm_c3_pc_wm(1); atomic_store(&g_wm_cmd, cmd);
        if (cmd) { pthread_t t; if (!pthread_create(&t, NULL, c3_wm_check, (void *)(intptr_t)atomic_load(&g_c3_wm_ton))) pthread_detach(t); } else c3_pad_or(DM_BTN_MINUS);
    } else if ((cmd = atomic_exchange(&g_wm_cmd, 0))) { if (!dm_c3_pc_wm(0) && dm_c3_ctx_set() == 2) c3_pulse(DM_BTN_MINUS, 70); }   // (the menu open and the player standing still: - let go closes it too)
    else c3_pad_clear(DM_BTN_MINUS);
    void dm_c3_wm_minus(int held); dm_c3_wm_minus(on);   // (patch-c3slow1, loader.c) the game's time back to normal as soon as − is let go
    LOG("[c3act] MENU ARMA %s", cmd ? on ? "on: its own command" : "off: its own command" : on ? "on: − held" : "off: − let go");
}
static void *c3_wm_late(void *a) { (void)a; usleep(400000); atomic_store(&g_c3_mac_t[2], mono_ns()); c3_wm_set(1); return NULL; }
static _Atomic int g_bow_unlatch;   // (patch-c3bow2)
static pthread_mutex_t g_li_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_li_btn; static int32_t g_li[4];   // the last input the touch handler sent
static void *c3_bow_aimoff(void *a) {
    (void)a; usleep(200000);
    if (!(atomic_load(&g_touch_btn) & DM_BTN_ZR)) {   // (shot and not drawn again)
        atomic_store(&g_bow_unlatch, 1); atomic_fetch_and(&g_touch_btn, ~(uint64_t)DM_BTN_ZL);
        pthread_mutex_lock(&g_li_mu); g_li_btn &= ~(uint64_t)DM_BTN_ZL; uint64_t b = g_li_btn; int32_t l[4] = {g_li[0], g_li[1], g_li[2], g_li[3]}; pthread_mutex_unlock(&g_li_mu);
        dm_input_set(b, l[0], l[1], l[2], l[3]);
        atomic_store(&g_press_t[__builtin_ctzll(DM_BTN_ZL)], 0);   // (patch-c3bow3) ZL's look let go too: its cyan ring went on after the aim went off
        static int n; if (n++ < 100) LOG("[c3bow] arrow shot: the aim off"); }
    return NULL;
}
static int c3_aimwins(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_AIM_WINS"); v = !(e && !atoi(e)); } return v; }   // (c3aim1) DM_C3_AIM_WINS=0: the run takes the aim off, as before
void dm_c3_aim_drop(void);
void dm_c3_aim_drop(void) {   // (c3aim1) loader.c: the weapon in hand changed: the aim switch goes off now, not at the next touch
    if (!g_zl_latched || zr_hold()) return;
    g_zl_latched = 0; atomic_fetch_and(&g_touch_btn, ~(uint64_t)DM_BTN_ZL);
    pthread_mutex_lock(&g_li_mu); g_li_btn &= ~(uint64_t)DM_BTN_ZL; uint64_t b = g_li_btn; int32_t l[4] = {g_li[0], g_li[1], g_li[2], g_li[3]}; pthread_mutex_unlock(&g_li_mu);
    dm_input_set(b, l[0], l[1], l[2], l[3]); atomic_store(&g_press_t[__builtin_ctzll(DM_BTN_ZL)], 0);
    static int n; if (n++ < 200) LOG("[c3zl] aim off: weapon changed");
}
// (c3tapmin1) the game reads the pad once a frame (33 ms, 50 at times): a very short touch on a key fell between two readings and was lost (log 155752: X, the crouch, Down at 30 ms).
// Let go sooner than DM_C3_TAP_MIN_MS (default 90, 0: off), the key stays pressed for the game until then. Not the fire (a second shot) nor the aim (its own rules)
#define C3_TAPMIN (DM_BTN_A | DM_BTN_B | DM_BTN_X | DM_BTN_Y | DM_BTN_RS | DM_BTN_L | DM_BTN_R | DM_BTN_LEFT | DM_BTN_RIGHT | DM_BTN_DOWN)
static void *c3_tapmin_thread(void *a) { uintptr_t v = (uintptr_t)a; usleep((useconds_t)(v >> 32) * 1000); c3_pad_due(v & 0xffffffffu); return NULL; }
static void c3_tapmin(uint64_t down, uint64_t up, int64_t now) {
    static int ms = -1; static int64_t t0[16]; if (ms < 0) { const char *e = getenv("DM_C3_TAP_MIN_MS"); ms = e ? atoi(e) : 90; }
    if (ms <= 0 || !dm_is_c3() || atomic_load(&g_pads)) return;
    for (int i = 0; i < 16; i++) { uint64_t bit = 1ull << i; if (!(C3_TAPMIN & bit)) continue;
        if (down & bit) t0[i] = now;
        if (!(up & bit) || !t0[i]) continue;
        int d = (int)((now - t0[i]) / 1000000); t0[i] = 0;
        static int n; if (i == 0 && n < 300) { n++; LOG("[c3tapmin] crouch held %d ms%s", d, d < ms ? ": kept to the end" : ""); }
        if (d >= ms || (atomic_load(&g_c3_pad) & bit)) continue;   // long enough, or already kept pressed by something else
        c3_pad_hold(bit, (unsigned)(ms - d)); pthread_t t; if (pthread_create(&t, NULL, c3_tapmin_thread, (void *)((uintptr_t)(ms - d) << 32 | (uintptr_t)bit))) c3_pad_clear(bit); else pthread_detach(t); }
}
static void c3_macro_down(uint64_t down) {
    int64_t now = mono_ns();
    if (down & DM_C3_BTN_GRENADE) { atomic_store(&g_c3_mac_t[0], now);
        if (dm_c3_pc_key && !atomic_load(&g_pads) && dm_c3_ctx_mask() == ~0u && dm_c3_pc_key(4)) LOG("[c3act] GRANATA: its own command");   // (c3bomba2) at the touch
        else { pthread_t t; if (!pthread_create(&t, NULL, c3_gren_thread, NULL)) pthread_detach(t); LOG("[c3act] GRANATA: X twice"); } }
    if (down & DM_C3_BTN_NIGHTVIS) { atomic_store(&g_c3_mac_t[1], now); c3_night_tap(); }
    if (down & DM_C3_BTN_WEAPONMENU) {
        // (patch-c3visor1) with the visor on the game does not open the weapon menu, and − let go opened the suit's (log 090549, 1074 s and 1082 s): Up first
        // (the visor off), − held 0.4 s later
        int dm_c3_visor_on(void) __attribute__((weak));
        if (!atomic_load(&g_c3_wm) && dm_c3_visor_on && dm_c3_visor_on()) { c3_visor_tap(); pthread_t t; if (!pthread_create(&t, NULL, c3_wm_late, NULL)) pthread_detach(t); LOG("[c3act] MENU ARMA with the visor on: Up first, − in 0.4 s"); }
        else if (!atomic_load(&g_c3_wm) && g_zl_latched) {   // (c3wmzl2) the aim switch on: − with ZL held opened the suit's menu. The aim off first, − held 0.4 s later
            g_zl_latched = 0; atomic_store(&g_c3_mac_t[2], now); pthread_t t; if (!pthread_create(&t, NULL, c3_wm_late, NULL)) pthread_detach(t); LOG("[c3act] MENU ARMA while aiming: the aim off first"); }
        else { atomic_store(&g_c3_mac_t[2], now); c3_wm_set(!atomic_load(&g_c3_wm)); } }
}
static int64_t c3_macro_pressed(uint64_t bit) {   // dm_overlay_pressed: lit a moment after the touch
    int64_t now = mono_ns(); int k = bit == DM_C3_BTN_GRENADE ? 0 : bit == DM_C3_BTN_NIGHTVIS ? 1 : 2;
    // (c3verde1) the user: in the tutorial it stayed green for 2 or 3 seconds. It was lit for as long as the menu was waited for, 3 s where the game does not open it; now a moment after the touch, as the others
    int64_t t = atomic_load(&g_c3_mac_t[k]); return t && now - t < 250000000 ? t : 0;
}
// patch-c3wheel1 (NxBridge, Crysis 3): the actions' wheel (overlay_layout.h ov_c3_wheel_*). The finger on it: held DM_C3_WHEEL_MS (default 180) or moved
// DM_C3_WHEEL_DEAD of the height (default 0.05) from where it went down, the wheel is open and the finger's direction picks an action (a vibration at each change;
// a few degrees of give so it does not flicker between two); letting go does it (in the middle: nothing). Let go sooner, unmoved: the last action again.
// gfx_vk_present.c reads it (dm_c3_wheel). Not with a controller in use, and only on the game's pad
// patch-c3wheel2: the wheel's tick, stronger than the gamepad's tap (haptics_android.c vib_tap: 14 ms at 140 of 255, or the system's click; the user found it
// weak): DM_C3_WHEEL_VIB_MS (default 30) at DM_C3_WHEEL_VIB_AMP (1..255, default 255) on the phone's vibrator, from a thread of its own (a vibrate call is a
// binder transaction). Nothing with Rumble off in the menu; without a vibrator it can drive (or if starting it failed) the ordinary tap
static pthread_mutex_t g_wv_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_wv_cv = PTHREAD_COND_INITIALIZER;
static int g_wv_req, g_wv_state, g_wv_mode = 1;   // (patch-c3ing4) mode 1 the tick, 2 the strong one   // a tick asked for; 0 not started, 2 starting, 1 running, -1 none
static void *c3_wv_thread(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "c3vib");
    JavaVM *vm = g_host.vm; jobject act = g_host.activity ? g_host.activity : g_na_act ? g_na_act->clazz : NULL; JNIEnv *E = NULL;
    jobject vib = NULL; jclass cVE = NULL; jmethodID mOne = NULL, mVib = NULL, mPre = NULL; int amp_ok = 0;
    if (vm && act && (*vm)->AttachCurrentThread(vm, &E, NULL) == JNI_OK) {
        jclass cA = (*E)->GetObjectClass(E, act); jmethodID mGS = cA ? (*E)->GetMethodID(E, cA, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
        jstring nm = mGS ? (*E)->NewStringUTF(E, "vibrator") : NULL; jobject v = nm ? (*E)->CallObjectMethod(E, act, mGS, nm) : NULL;
        if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); v = NULL; }
        jclass cV = v ? (*E)->FindClass(E, "android/os/Vibrator") : NULL, ve = cV ? (*E)->FindClass(E, "android/os/VibrationEffect") : NULL;
        if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); ve = NULL; }
        if (ve) {
            jmethodID mHas = (*E)->GetMethodID(E, cV, "hasVibrator", "()Z"), mAmp = (*E)->GetMethodID(E, cV, "hasAmplitudeControl", "()Z");
            mVib = (*E)->GetMethodID(E, cV, "vibrate", "(Landroid/os/VibrationEffect;)V"); mOne = (*E)->GetStaticMethodID(E, ve, "createOneShot", "(JI)Landroid/os/VibrationEffect;");
            if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); mVib = NULL; }
            mPre = (*E)->GetStaticMethodID(E, ve, "createPredefined", "(I)Landroid/os/VibrationEffect;");   // (patch-c3ing4; Android 10+)
            if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); mPre = NULL; }
            int has = mVib && mOne && mHas ? (*E)->CallBooleanMethod(E, v, mHas) : 0;
            if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); has = 0; }
            if (has) { vib = (*E)->NewGlobalRef(E, v); cVE = (*E)->NewGlobalRef(E, ve); amp_ok = mAmp ? (*E)->CallBooleanMethod(E, v, mAmp) : 0; if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); amp_ok = 0; } }
        }
    }
    int ms = 30, amp = 255; { const char *e = getenv("DM_C3_WHEEL_VIB_MS"); if (e && atoi(e) > 0 && atoi(e) <= 200) ms = atoi(e); e = getenv("DM_C3_WHEEL_VIB_AMP"); if (e && atoi(e) > 0 && atoi(e) <= 255) amp = atoi(e); }
    pthread_mutex_lock(&g_wv_mu); g_wv_state = vib ? 1 : -1; pthread_mutex_unlock(&g_wv_mu);
    LOG("[c3wheel] vibration: %s (%d ms, strength %s)", vib ? "the phone's vibrator" : "none of its own, the ordinary tap", ms, vib && amp_ok ? (amp == 255 ? "255 of 255" : "set") : "the motor's own");
    if (!vib) { if (E) (*vm)->DetachCurrentThread(vm); return NULL; }
    for (;;) {
        pthread_mutex_lock(&g_wv_mu); while (!g_wv_req) pthread_cond_wait(&g_wv_cv, &g_wv_mu); g_wv_req = 0; pthread_mutex_unlock(&g_wv_mu);
        jobject e = g_wv_mode == 1 && mPre ? (*E)->CallStaticObjectMethod(E, cVE, mPre, (jint)2)   // EFFECT_TICK
                                           : (*E)->CallStaticObjectMethod(E, cVE, mOne, (jlong)ms, (jint)(amp_ok ? amp : -1));
        if (e && !(*E)->ExceptionCheck(E)) (*E)->CallVoidMethod(E, vib, mVib, e);
        if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
        if (e) (*E)->DeleteLocalRef(E, e);
    }
    return NULL;
}
static void c3_wheel_buzz(void) {
    if (!atomic_load(&g_hapt)) return;   // (the menu's Touch feedback)
    // (patch-c3ing4) DM_C3_WHEEL_VIB: "tick" (the phone's own light scrolling tick, VibrationEffect.EFFECT_TICK, as when a list or a picker is dragged),
    // "tap" (the default: the gamepad's buttons' click), "forte" (DM_C3_WHEEL_VIB_MS at DM_C3_WHEEL_VIB_AMP, patch-c3wheel2)
    static int mode = -1; if (mode < 0) { const char *e = getenv("DM_C3_WHEEL_VIB"); mode = e && !strcmp(e, "tick") ? 1 : e && !strcmp(e, "forte") ? 2 : 0; }   // (c3vibra1) the user did not like the tick: the same tap as the other keys
    if (!mode) { dm_haptics_android_tap_soft(); return; }   // the user: the cross's hardly felt
    g_wv_mode = mode;
    pthread_mutex_lock(&g_wv_mu); int st = g_wv_state;
    if (st == 0) { pthread_t t; if (pthread_create(&t, NULL, c3_wv_thread, NULL)) g_wv_state = -1; else { pthread_detach(t); g_wv_state = 2; } st = g_wv_state; }
    if (st != -1) { g_wv_req = 1; pthread_cond_signal(&g_wv_cv); }   // (asked while it starts: played once it runs)
    pthread_mutex_unlock(&g_wv_mu);
    if (st == -1) dm_haptics_android_tap();
}
static struct { int id, moved, sel, last; } g_wh = {-1, 0, -1, -1};
static _Atomic int g_wh_moved, g_wh_sel = -1, g_wh_last = -1;
static int c3_wheel_ms(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_WHEEL_MS"); v = e && atoi(e) >= 0 ? atoi(e) : 180; } return v; }
static float c3_wheel_dead(void) { static float v = -1; if (v < 0) { const char *e = getenv("DM_C3_WHEEL_DEAD"); v = e && atof(e) > 0.005 && atof(e) < 0.3 ? (float)atof(e) : 0.03f; } return v; }   // (c3croceswipe1) the user wanted the shortest swipe: 0.03 of the height, about 2 mm (was 0.05), still above a tap's own wobble
static int c3_wheel_holdopen(void) {   // (c3wheeldrag1) the user: the wheel opens only when the finger drags, not when it stays on it. DM_C3_WHEEL_HOLDOPEN=1: also after the hold, as before
    static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_WHEEL_HOLDOPEN"); v = e && atoi(e) > 0; } return v; }
static int c3_wheel_open_at(int64_t now) { int64_t t0 = atomic_load(&g_wh_t0); return t0 && (atomic_load(&g_wh_moved) || (c3_wheel_holdopen() && now - t0 >= (int64_t)c3_wheel_ms() * 1000000)); }
int dm_c3_wheel(int *sel, int *last) { *sel = atomic_load(&g_wh_sel); *last = atomic_load(&g_wh_last); return c3_wheel_open_at(mono_ns()); }   // 1: open
// (patch-c3swipe1) a swipe: the action is chosen by the direction as before, but the wheel is drawn only once the finger has stayed on it DM_C3_WHEEL_SHOW_MS
// (default 300): a quick swipe shows nothing, a finger that waits sees the 4 icons
int dm_c3_wheel_show(void) {
    static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_WHEEL_SHOW_MS"); v = e && atoi(e) >= 0 ? atoi(e) : 300; }
    int64_t t0 = atomic_load(&g_wh_t0); return t0 && (atomic_load(&g_wh_moved) || c3_wheel_holdopen()) && mono_ns() - t0 >= (int64_t)v * 1000000;   // (c3wheeldrag1) drawn only once dragged
}
static int c3_wheel_pick(float dx, float dy, float dead, int cur, int n) {   // the place (of n) the finger points at, -1 the middle (patch-c3wsel1: n icons)
    float m = hypotf(dx, dy); if (n <= 0 || m < dead * (cur >= 0 ? 0.7f : 1.0f)) return -1;
    float a = atan2f(dy, dx), sl = 6.2831853f / (float)n;
    if (cur >= 0 && cur < n && fabsf(remainderf(a - ov_c3_wheel_angle(cur, n), 6.2831853f)) < sl / 2 + 0.14f) return cur;   // half a slice and 8 degrees: it stays
    int s = (int)lroundf((a + 1.5707963f) / sl); return (s % n + n) % n;
}
int dm_c3_arrow_on(void) __attribute__((weak)), dm_c3_bow_now(void) __attribute__((weak));   // loader.c
static void c3_wheel_do(int ctl) {   // (patch-c3wsel1) control ctl's action, as a touch of it: a tap (held if the game asked for a hold), the action buttons' own
    if (ctl < 0 || ctl >= OV_N || !ov_c3_wheel_can(&OV_CTLS[ctl])) return;
    g_wh.last = ctl; atomic_store(&g_wh_last, ctl);
    if (OV_CTLS[ctl].btn == DM_BTN_DOWN && dm_c3_arrow_on && dm_c3_arrow_on() && dm_c3_bow_now && dm_c3_bow_now() == 1) {   // (c3frecce5) the user: with the bow in hand its key put it away: a hold let go too early changed the weapon.
        uint32_t dm_c3_hint_mask(void); if (!(dm_c3_hint_mask() & DM_BTN_DOWN)) return; }   // The bow's key only takes it out now (the weapon key changes it), unless the game itself asks for the key
    static int n; if (n++ < 200) LOG("[c3wheel] %s", OV_CTLS[ctl].name);
    if (atomic_load(&g_pads)) return;
    uint32_t dm_c3_hint_pressed(uint32_t); uint32_t b = (uint32_t)OV_CTLS[ctl].btn;
    if (b & (DM_C3_BTN_GRENADE | DM_C3_BTN_NIGHTVIS | DM_C3_BTN_WEAPONMENU)) {   // GRANATA (X twice), NANOVISIONE (Up held), MENU ARMI (Minus kept held)
        (void)dm_c3_hint_pressed(b); c3_macro_down(b); return;
    }
    if (b == DM_BTN_UP) { (void)dm_c3_hint_pressed(DM_BTN_UP); c3_visor_tap(); return; }   // the visor: Up tapped (patch-c3act2)
    // (patch-c3ing2) 250 ms for Left and Right: the game takes those only once held 0.15 s (defaultProfile.xml pressTriggerDelay); the others 200 ms
    if (c3_pc_ask(b)) { (void)dm_c3_hint_pressed(b); return; }   // (c3pc4)
    if ((b & DM_BTN_X) && c3_x_waits()) { (void)dm_c3_hint_pressed(b); return; }   // (c3tocco2)
    if ((b & DM_BTN_X) && dm_c3_pc_off) dm_c3_pc_off();   // (c3pc4)
    uint32_t ah = dm_c3_hint_pressed(b); if (ah) c3_autohold(ah); else c3_pulse(b, b & (DM_BTN_LEFT | DM_BTN_RIGHT) ? 250 : 200);
}
// (c3frecce) the user's idea: the bow's place in the cross, held 0.3 s: the four places become the four kinds of arrow (loader.c c3_arw_tick); the finger moves on to one and lifts. Lifted without
// moving: the bow, as a quick swipe does. The stay is seen by whoever comes first, a touch or the drawing (a still finger sends nothing)
static _Atomic int64_t g_arr_t; static _Atomic int g_arr_on, g_arr_sel = -1, g_arr_x, g_arr_y, g_arr_ox, g_arr_oy;
void dm_c3_arrow_ask(void) __attribute__((weak)); void dm_c3_arrow_set(int k) __attribute__((weak)); int dm_c3_arrow_mask(void) __attribute__((weak)), dm_c3_arrow_on(void) __attribute__((weak)), dm_c3_bow_now(void) __attribute__((weak));
static _Atomic int g_arr_W = 2400, g_arr_H = 1080; static void c3_arrows_place(float W, float H);   // the window, from the last touch
// (c3freccia3) the user: with the bow in hand the arrow changes as the finger passes over it, not only as it lifts. On its picture at once; pointed at from outside the pictures after 30 ms, else going from one
// to the next asked for the one between. Seen by whoever comes first, a touch or the drawing. A bow taken out by this same touch: as the finger lifts, as before
static _Atomic int g_arr_live, g_arr_onp, g_arr_done = -1; static _Atomic int64_t g_arr_sel_t; static int g_bk_id, g_bk_done;
static void c3_arrows_live(void) {
    int s = atomic_load(&g_arr_sel), o = atomic_load(&g_arr_done); if (s < 0 || s == o || !atomic_load(&g_arr_live) || !atomic_load(&g_arr_on)) return;
    if (!atomic_load(&g_arr_onp) && mono_ns() - atomic_load(&g_arr_sel_t) < 30000000) return;
    int m = dm_c3_arrow_mask ? dm_c3_arrow_mask() : -1; if (!(m >> s & 1) || dm_c3_ctx_mask() != ~0u || dm_c3_bow_now() != 1) return;
    if (atomic_compare_exchange_strong(&g_arr_done, &o, s)) dm_c3_arrow_set(s);
}
static int c3_arrows_open(void) {
    if (atomic_load(&g_arr_on)) return 1; int64_t t = atomic_load(&g_arr_t); if (!t || mono_ns() - t < 200000000 /* (c3freccia1) was 0.3 s */ || !dm_c3_arrow_on || !dm_c3_arrow_on() || atomic_load(&g_pads)) return 0;
    int z = 0; if (atomic_compare_exchange_strong(&g_arr_on, &z, 1)) { c3_arrows_place((float)atomic_load(&g_arr_W), (float)atomic_load(&g_arr_H)); atomic_store(&g_arr_sel, -1); atomic_store(&g_arr_done, -1); atomic_store(&g_arr_live, dm_c3_bow_now && dm_c3_bow_now() == 1 && !(g_bk_id >= 0 && g_bk_done)); dm_c3_arrow_ask(); c3_wheel_buzz(); }
    return 1;
}
int dm_c3_arrows(int *sel, float *x, float *y); int dm_c3_arrows(int *sel, float *x, float *y) { int o = c3_arrows_open(); if (o) c3_arrows_live(); *sel = atomic_load(&g_arr_sel); *x = (float)atomic_load(&g_arr_ox); *y = (float)atomic_load(&g_arr_oy); return o; }   // gfx_vk_present.c: they are drawn round x, y
// (c3frecce2) the user: hard to slide to one. They were drawn round the cross while the way was measured from the finger, off to its side. (c3frecce4) Round the finger they were under it: round the
// cross (or the bow's own key) again, moved in from the screen's edge, and the finger's place is measured from there too: it goes to the picture it sees. Nothing is chosen until it has really moved
static int we_wheel_ctl(void); static _Atomic int g_arr_ctl = -1;   // the control they are round
static void c3_arrows_place(float W, float H) {
    float m = OV_C3_ARR_ROOM * H, x = (float)atomic_load(&g_arr_x), y = (float)atomic_load(&g_arr_y); int c = atomic_load(&g_arr_ctl); if (c >= 0) { float b[4]; ov_box(&OV_CTLS[c], W, H, b); x = b[0]; y = b[1]; } atomic_store(&g_arr_ox, (int)lroundf(fminf(fmaxf(x, m), W - m))); atomic_store(&g_arr_oy, (int)lroundf(fminf(fmaxf(y, m), H - m)));
}
// (c3scelta1) the user: once open the way was too long: it was measured from the arrows' middle, which the finger is off from. A small movement (0.022 of the height, about 1.5 mm) from where the finger was as they
// opened is enough now, in the arrow's direction; the start follows a finger that goes on, so another one is as near; a finger that is on a picture takes that one. Back at the start: none
// (c3freccia1) the user: from the cross he had to go right onto the arrow. The finger that has slid to the bow's place is on one of the pictures as they open, and that one won over the way it moved: the picture it
// starts on counts only once the finger has left it
static int c3_arrow_at(float x, float y, float H) {   // the picture under x, y, -1 none
    for (int i = 0; i < 4; i++) { float a = ov_c3_wheel_angle(i, 4); if (hypotf(x - (float)atomic_load(&g_arr_ox) - cosf(a) * OV_C3_ARR_R * H, y - (float)atomic_load(&g_arr_oy) - sinf(a) * OV_C3_ARR_R * H) < 0.5f * OV_C3_ARR_D * H) return i; }
    return -1;
}
// (c3freccia4) the user: the way from one to the next was too long (12 mm between two pictures). As a small stick: its middle where the finger was as they opened, 0.028 of the height (about 2 mm) one way picks that
// way's arrow, a small circle passes over the four. The middle follows a finger that goes further than 0.040. A picture counts for a finger that really goes to it: any but the one it started on, and that one too after another
static int c3_arrows_move(float x, float y, float H) {   // the finger at x, y: the kind it points at, -1 none
    static int64_t of; static int on0, far; static float sx, sy; int64_t t = atomic_load(&g_arr_t);
    if (t != of) { of = t; far = 0; sx = (float)atomic_load(&g_arr_x); sy = (float)atomic_load(&g_arr_y); on0 = c3_arrow_at(sx, sy, H); }
    int at = c3_arrow_at(x, y, H), cur = atomic_load(&g_arr_sel); if (at >= 0 && at != on0) far = 1;
    float dx = x - sx, dy = y - sy, d = hypotf(dx, dy), tr = 0.040f * H;
    int s = far && at >= 0 ? at : c3_wheel_pick(dx, dy, 0.028f * H, cur, 4);
    if (d > tr) { sx = x - dx * tr / d; sy = y - dy * tr / d; }
    atomic_store(&g_arr_onp, s >= 0 && s == at && far); if (s != cur) atomic_store(&g_arr_sel_t, mono_ns());
    atomic_store(&g_arr_sel, s); c3_arrows_live(); return s;
}
static int g_bk_id = -1, g_bk_ctl = -1; static _Atomic int g_bk_lit = -1; static _Atomic int64_t g_bk_t; int dm_c3_car_pad(void);
static void c3_wheel_reset(void) { atomic_store(&g_arr_t, 0); atomic_store(&g_arr_on, 0); atomic_store(&g_arr_sel, -1); g_wh.id = -1; g_wh.moved = 0; g_wh.sel = -1; atomic_store(&g_wh_moved, 0); atomic_store(&g_wh_sel, -1); atomic_store(&g_wh_t0, 0); }
static void c3_arrows_done(int s, int bow) {   // the finger lifted on kind s (-1 none); bow: the control that takes the bow out
    int held = dm_c3_bow_now && dm_c3_bow_now() == 1, m = dm_c3_arrow_mask ? dm_c3_arrow_mask() : -1;
    if (dm_c3_ctx_mask() != ~0u || (s >= 0 && !(m >> s & 1))) return;   // (none of that kind)
    if (!held && bow >= 0) c3_wheel_do(bow); if (s >= 0) dm_c3_arrow_set(s);
}
// (c3frecce2) the bow's key on the pad does it too: held 0.3 s the arrows open round the finger, a tap takes the bow as before (as the finger lifts)
static int c3_bowkey_is(int c) { return c >= 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_DOWN && !strcmp(OV_CTLS[c].name, "dpad_down") && atomic_load(&g_cset) == 0; }
static int g_bk_done;
static int c3_bowkey_touch(int id, int c, float x, float y, float W, float H, int up, int cancel) {   // 1: the finger is the arrows', not a plain press
    atomic_store(&g_arr_W, (int)W); atomic_store(&g_arr_H, (int)H);
    if (g_bk_id != id) {
        if (up || !c3_bowkey_is(c) || atomic_load(&g_pads) || dm_c3_ctx_mask() != ~0u || dm_c3_car_pad() || !dm_c3_arrow_on || !dm_c3_arrow_on() || mono_ns() - g_dt_down[id] > 100000000) return 0;   // (at its touch only)
        c3_wheel_reset(); g_bk_id = id; g_bk_ctl = c; atomic_store(&g_arr_ctl, c); atomic_store(&g_arr_x, (int)lroundf(x)); atomic_store(&g_arr_y, (int)lroundf(y)); atomic_store(&g_arr_t, g_dt_down[id]); atomic_store(&g_bk_t, g_dt_down[id]); atomic_store(&g_bk_lit, c);   // (c3scelta1) the user: this key's vibration, hardly felt, only as the choice starts (c3_arrows_open)
        g_bk_done = !dm_c3_bow_now || dm_c3_bow_now() != 1; if (g_bk_done) c3_wheel_do(c);   // (c3pc4) the bow comes at the touch; the arrows open meanwhile, if the finger stays
        return 1;
    }
    int open = c3_arrows_open(), s = -1; if (open) s = c3_arrows_move(x, y, H); else { atomic_store(&g_arr_x, (int)lroundf(x)); atomic_store(&g_arr_y, (int)lroundf(y)); }
    if (!up) return 1;
    int bow = g_bk_ctl; g_bk_id = -1; atomic_store(&g_bk_lit, -1); c3_wheel_reset(); if (cancel) return 1;
    if (open) c3_arrows_done(s, g_bk_done ? -1 : bow); else if (!g_bk_done && dm_c3_ctx_mask() == ~0u) c3_wheel_do(bow);
    return 1;
}
static void c3_wheel_touch(int id, float x, float y, float H, int up, int cancel) {   // the finger id on the wheel at (x, y); up: lifted
    if (dm_c3_cross_off()) { c3_wheel_reset(); return; }   // (c3cross3) the cross off: the wheel does nothing
    int64_t now = mono_ns();
    if (g_wh.id != id) { c3_wheel_reset(); g_wh.id = id; atomic_store(&g_wh_t0, g_dt_down[id] ? g_dt_down[id] : now); if (!cancel) c3_wheel_buzz(); }   // (the user: a buzz at every place the finger passed was a run of dry clicks. One at the touch, one when the finger lifts on a picked place)
    float dx = x - g_ptr_origin[id][0], dy = y - g_ptr_origin[id][1], dead = c3_wheel_dead() * H;
    if (!g_wh.moved && hypotf(dx, dy) >= dead) { g_wh.moved = 1; atomic_store(&g_wh_moved, 1); }
    int open = c3_wheel_open_at(now);
    int items[OV_C3_WHEEL_N], ni = dm_c3_wheel_items(items);   // (patch-c3wsel1)
    if (g_wh.id == id && g_bk_id < 0) atomic_store(&g_arr_ctl, we_wheel_ctl());
    if (open && c3_arrows_open()) {   // (c3frecce) the arrows are up
        int s = c3_arrows_move(x, y, H); if (!up) return;
        int bow = g_wh.sel >= 0 && g_wh.sel < ni ? items[g_wh.sel] : -1; c3_wheel_reset(); if (!cancel) c3_arrows_done(s, bow);
        return;
    }
    atomic_store(&g_arr_x, (int)lroundf(x)); atomic_store(&g_arr_y, (int)lroundf(y));
    if (open) { int s = c3_wheel_pick(dx, dy, dead, g_wh.sel, ni); if (s >= 0 && items[s] < 0) s = -1;   // (patch-c3wsel2: an empty place = nothing)
        if (s != g_wh.sel) { g_wh.sel = s; atomic_store(&g_wh_sel, s); atomic_store(&g_arr_t, s >= 0 && !strcmp(OV_CTLS[items[s]].name, "dpad_down") ? now : 0); } }
    if (!up) return;
    int s = g_wh.sel, last = g_wh.last; c3_wheel_reset();
    if (cancel || dm_c3_ctx_mask() != ~0u) return;
    if (open) { if (s >= 0 && s < ni && items[s] >= 0) { c3_wheel_buzz(); c3_wheel_do(items[s]); } }   // (the control at that place, patch-c3wsel1; s < 0, the middle: nothing)
    else if (last >= 0 && whl_has(0, last) && !whl_on_map(last)) c3_wheel_do(last);   // a quick tap: the last one again (if still in the wheel); it buzzed at the touch
}
// patch-c3hub1 (NxBridge, Crysis 3): the gear's row (overlay_layout.h ov_c3_hub_*). g_hub_open: the row is up (since g_hub_t0); g_hub_id, g_hub_item: the finger on one
// of its icons and which. gfx_vk_present.c reads it (dm_c3_hub)
static _Atomic int g_hub_open, g_hub_item = -1; static _Atomic int64_t g_hub_t0; static int g_hub_id = -1;
int dm_c3_pm(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_PM"); v = !(e && atoi(e) == 0); } return v; }   // (c3pm1) + and - always shown either side of the gear
static int c3_hub_live(void) { return ov_c3_hub_on() && dm_overlay_visible() == 1 && !atomic_load(&g_pads); }   // the gear is the hub's now (patch-c3hub2: in every pad)
// (patch-c3hub2) the row's icons (their order: below): 0 Menu Crysis (+), 1 Menu tuta (−), 2 nx2Arm. The game's pad all three; a menu's pad no Menu tuta (its − stays a
// button of its own where the pad has it), and Menu Crysis only where that pad has + (the game takes + there)
int dm_c3_suit_popup(void) __attribute__((weak));   // loader.c
int dm_c3_hub_items(int *out) {
    uint32_t m = dm_c3_ctx_mask(); int n = 0;
    if (dm_c3_suit_popup && dm_c3_suit_popup() >= 0) { if (!ov_c3_pm()) out[n++] = 2; return n; }   // (c3tuta3) the user: + is no use in the suit's menu (it left it for the pause): the gear opens nx2Arm's at once
    uint32_t dm_c3_hint_mask(void);
    int play = m == ~0u; if (play || (m & DM_BTN_PLUS) || (dm_c3_hint_mask() & DM_BTN_PLUS)) out[n++] = 0;   // (patch-c3pause1: or the game asks for + there)
    if (!ov_c3_pm()) out[n++] = 2;   // (c3ordine1) the user: + on the left, nx2Arm in the middle, the suit on the right, as + and - stand round the gear (c3pm1: with those shown the gear itself is nx2Arm's)
    if (play) out[n++] = 1;
    return n;
}
int dm_c3_hub(int *item) {   // 0: the button is nx2Arm's menu button; 1: the gear, its row shut; 2: its row open (*item: the icon a finger is on, -1 none)
    *item = atomic_load(&g_hub_item); if (!c3_hub_live()) { atomic_store(&g_hub_open, 0); return 0; }   // (left the game's pad: the row goes)
    if (ov_c3_pm()) return 2;   // (c3pm1) + and - always shown
    if (atomic_load(&g_hub_open) && *item < 0 && mono_ns() - atomic_load(&g_hub_t0) > 6000000000LL) atomic_store(&g_hub_open, 0);   // 6 s untouched: it goes
    return atomic_load(&g_hub_open) ? 2 : 1;
}
static int c3_hub_down(int id, float x, float y, float W, float H, int c) {   // a finger went down: 1 when it is on one of the row's icons (the hub's finger then)
    int it0; if (!ov_c3_pm() && !atomic_load(&g_hub_open)) return 0;
    if (dm_c3_hub(&it0) != 2) { atomic_store(&g_hub_open, 0); return 0; }
    int its[OV_C3_HUB_N], ni = dm_c3_hub_items(its);
    const ov_ctl *m = ov_c3_hub_ctl(OV_CTLS); int it = m ? ov_c3_hub_at(m, W, H, x, y, ni) : -1; if (it >= 0) it = its[it];   // (patch-c3hub2: the place's icon)
    if (it >= 0) { g_hub_id = id; atomic_store(&g_hub_item, it); dm_haptics_android_tap(); return 1; }
    if (!(c >= 0 && OV_CTLS[c].kind == OV_MENU)) atomic_store(&g_hub_open, 0);   // elsewhere: the row goes (the touch does what it does); on the gear its tap shuts it
    return 0;
}
static int c3_hub_up(float x, float y, float W, float H, int cancel) {   // the hub's finger lifted: on the icon it went down on, that icon's action; 1 = open nx2Arm's menu
    int it = atomic_exchange(&g_hub_item, -1); g_hub_id = -1;
    const ov_ctl *m = ov_c3_hub_ctl(OV_CTLS);
    int its[OV_C3_HUB_N], ni = dm_c3_hub_items(its), at = m ? ov_c3_hub_at(m, W, H, x, y, ni) : -1;
    if (cancel || it < 0 || !m || at < 0 || its[at] != it) return 0;   // slid off: nothing (the row stays)
    atomic_store(&g_hub_open, 0);
    static const char *const nm[OV_C3_HUB_N] = {"Menu Crysis (+)", "Menu tuta (-)", "nx2Arm"}; static int n; if (n++ < 200) LOG("[c3hub] %s", nm[it]);
    if (it == 0) c3_pulse(DM_BTN_PLUS, 150);
    else if (it == 1) {   // (a tap: − held is the weapon menu)
        if (atomic_load(&g_c3_wm)) c3_wm_set(0);   // (c3sepa1) − is held for the weapon menu: a short press cannot get through, the touch closes that menu
        else if (mono_ns() - atomic_load(&g_c3_wm_toff) > 150000000LL) c3_pulse(DM_BTN_MINUS, 120);   // (just let go: the game has to see it first, or the two are one press)
    }
    else return 1;
    return 0;
}
static int c3_hub_tap(void) {   // the gear tapped: 1 = the hub's (its row opened or shut), 0 = nx2Arm's menu as before
    if (!c3_hub_live() || ov_c3_pm()) return 0;   // (c3pm1: with + and - shown the gear opens nx2Arm's menu at once)
    { int its[OV_C3_HUB_N]; if (dm_c3_hub_items(its) == 1) { atomic_store(&g_hub_open, 0); return 0; } }   // (patch-c3pause1) only nx2Arm in the row: the gear opens nx2Arm's menu at once
    int o = !atomic_load(&g_hub_open); if (o) atomic_store(&g_hub_t0, mono_ns());
    atomic_store(&g_hub_open, o); return 1;
}
static int g_back_id = -1, g_back_moved; static float g_back_gx, g_back_gy, g_back_x0, g_back_y0;   // nx2arm-c3: the finger on the back key of the menus' pads: a tap = B, a drag moves the key
static int c3_back_env(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_BACK"); v = e && atoi(e) > 0; } return v; }   // (patch-c3senzafreccia1) the menus' own back key: off (B is on the menu pads), DM_C3_BACK=1 brings it back
static int c3_back_on(void) { uint32_t m = dm_c3_ctx_mask(); return c3_back_env() && m != ~0u && (m & DM_BTN_B) && !(m & DM_BTN_MINUS) && (m & (1u << 8)); }   // (not where the pad has its own back key: the weapon and suit menus close with -)
static int g_use_id = -1; static uint64_t g_use_btn;   // (patch-c3use1) the finger on a pop-up button (USA / PRENDI: Y; AFFERRA: R3, patch-c3use6) and its button
// The hand (a weapon to pick up, a thing, a person or an alien to grab). A controller holds Y 0.3 s for it, and a hold let go sooner is a reload; on PC the use key takes at the press. (c3mano4) So the game's own
// PC command goes in at the touch (loader.c dm_c3_pc_use), asked again for 0.35 s at most until the game takes it: it cannot reload. No way in, or not taken: Y held once, however short the touch (c3mano2).
// DM_C3_HAND=0: Y only
static _Atomic int64_t g_hand_t; static _Atomic int g_hand_busy;
int64_t dm_c3_used_ns(void) __attribute__((weak)); int dm_c3_hand_ms(void) __attribute__((weak));   // loader.c: when the game last used or took something (-1 not known); how long ago the hand was on screen, in ms
static int c3_hand_fresh(void) {   // the hand has just gone, and not because something was taken: the finger was already on its way
    int64_t u = dm_c3_used_ns ? dm_c3_used_ns() : -1; return u >= 0 && dm_c3_hand_ms && dm_c3_hand_ms() <= 350 && mono_ns() - u > 2500000000LL;
}
int dm_c3_pc_use(void) __attribute__((weak));
static int c3_hand_there(void) {   // the hand on screen: 2 a weapon to pick up, 1 (c3mano6) anything else the game wants "use" for: a thing, a person or an alien to grab. The same 0.3 s of Y, the same command. Not the hacking one (3)
    int dm_c3_use_state(void), dm_c3_grab_state(void), u = dm_c3_use_state(); return u == 2 ? 2 : u == 1 || dm_c3_grab_state() == 2;
}
static void *c3_hand_thread(void *a) {
    (void)a; static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_HAND"); on = !(e && !atoi(e)); } int64_t t0 = atomic_load(&g_hand_t), u; int c = 0, took = 0; const char *how = "gone, nothing pressed";
    while (!c3_hand_there() && mono_ns() - t0 < 1200000000LL) usleep(5000);   // the hand had just gone as the finger came: it may be back in a moment
    if (c3_hand_there()) {
        int64_t t1 = mono_ns(); int seen = dm_c3_used_ns && dm_c3_used_ns() >= 0;   // seen: the game's yes can be read
        for (int way = 1; on && seen && way == 1 && dm_c3_pc_use && !took && mono_ns() - t1 < 350000000LL && c3_hand_there() && (way = dm_c3_pc_use()); ) { c++;
            for (int i = 0; i < (way == 2 ? 70 : 16) && !took && c3_hand_there(); i++) { usleep(5000); took = dm_c3_used_ns() > t1; } }   // (2: its yes is not read for this kind, the hand going away is)
        if (took || (c && !c3_hand_there())) how = "its own command";
        else {
            int64_t tp = mono_ns(); how = "Y held"; c3_pad_or(DM_BTN_Y); u = -1;
            for (int64_t el = 0; el < 450000000LL || (u >= 0 && u <= tp && el < 650000000LL); el = mono_ns() - tp) { usleep(5000); u = seen ? dm_c3_used_ns() : -1; }   // (a slow moment of the game's: up to 0.65 s)
            c3_pad_clear(DM_BTN_Y); took = u > tp;
        } }
    { static int n; if (n++ < 200) LOG("[c3mano] the hand: %s%s, asked %d time%s, %.2f s from the touch", how, took ? ", taken" : "", c, c == 1 ? "" : "s", (mono_ns() - t0) / 1e9); }
    atomic_store(&g_hand_busy, 0); return NULL;
}
static void c3_hand_tap(void) {
    uint32_t dm_c3_hint_pressed(uint32_t); int64_t now = mono_ns(), u = dm_c3_used_ns ? dm_c3_used_ns() : -1; dm_haptics_android_tap();
    if (u > 0 && now - u < 900000000LL) return;   // being taken right now
    (void)dm_c3_hint_pressed(DM_BTN_Y); c3_det_keys(DM_BTN_Y); atomic_store(&g_hand_t, now); if (atomic_exchange(&g_hand_busy, 1)) return;   // (already at it)
    pthread_t t; if (pthread_create(&t, NULL, c3_hand_thread, NULL)) atomic_store(&g_hand_busy, 0); else pthread_detach(t);
}
static uint64_t c3_pop_hit(float x, float y, float W, float H) {
    int dm_c3_use_state(void), dm_c3_grab_state(void); float u[3];
    static float use_hit = -1; if (use_hit < 0) { const char *e = getenv("DM_C3_USE_HIT"); use_hit = e && atof(e) > 0 ? (float)atof(e) : 1.45f; }   // (c3mano2) as wide as AFFERRA's (1.15: the user's thumb landed at 1.16, log 175451)
    if (ov_c3_lock_ctl(OV_CTLS) < 0 && (dm_c3_use_state() || c3_hand_fresh()) && ov_c3_pop_box(OV_CTLS, W, H, 0, u) && hypotf(x - u[0], y - u[1]) < u[2] * use_hit) return DM_BTN_Y;
    int gs = dm_c3_grab_state();   // (patch-c3use8) 1: R3 "special", 2: Y "use" on a person
    static float grab_hit = -1; if (grab_hit < 0) { const char *e = getenv("DM_C3_GRAB_HIT"); grab_hit = e && atof(e) > 0 ? (float)atof(e) : 1.45f;
        e = getenv("DM_C3_GRAB_SCALE"); grab_hit *= e && atof(e) > 0 ? (float)atof(e) : 1.35f; }   // (patch-c3grab1) the touch area grows with the icon   // (patch-c3skin4) AFFERRA: a wider touch area (the user missed it)
    if (gs && ov_c3_pop_box(OV_CTLS, W, H, 1, u) && hypotf(x - u[0], y - u[1]) < u[2] * grab_hit) return gs == 2 ? DM_BTN_Y : DM_BTN_RS;
    return 0;
}
static uint64_t c3_grab_hit(float x, float y, float W, float H) {   // (c3swipe6) only the grab (Y on a person) and the silent kill / kick (R3): not the USA / PRENDI hand
    int dm_c3_grab_state(void); float u[3]; int gs = dm_c3_grab_state();
    if (gs && ov_c3_pop_box(OV_CTLS, W, H, 1, u) && hypotf(x - u[0], y - u[1]) < u[2] * 1.45f * 1.35f) return gs == 2 ? DM_BTN_Y : DM_BTN_RS;
    return 0;
}
static _Atomic int64_t g_c3_tch_t; static _Atomic int g_c3_tch_n;   // (c3scena1) the last touch, the fingers down
int dm_c3_scene(void) __attribute__((weak));   // loader.c
// (c3scena1) the user: in a scene only the Y key (it skips it) stays; a touch brings the whole pad back, 3 s without one hides it again. Only what is drawn changes: every key answers
// as before, and in play a finger is always on the screen, so a scene seen where there is none does no harm. DM_C3_SCENE_HIDE=0: never
int dm_c3_scene_hide(void) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_SCENE_HIDE"); en = !(e && !atoi(e)); }
    int s = en && dm_c3_scene && dm_c3_scene(); return s && atomic_load(&g_c3_tch_n) <= 0 && mono_ns() - atomic_load(&g_c3_tch_t) > 3000000000LL;
}
// (c3tocco1) for the log: how often the finger's moves come (a line every 3000 of them, 20 at most), and each quick tap in play that found no key: the nearest key, and how far off in halves of it
static void tocco_moves(void) {
    static int64_t last, sum, most; static int n, lines; int64_t now = mono_ns(), d = now - last; last = now;
    if (d <= 0 || d > 60000000) return; n++; sum += d; if (d > most) most = d;
    if (n < 3000) return; if (lines++ < 20) LOG("[c3tocco] the finger's moves: %.0f a second, %.1f ms at most between two", n / (sum / 1e9), most / 1e6); n = 0; sum = most = 0;
}
static void tocco_dead(float x, float y, float W, float H) {
    static int lines; if (lines >= 200) return; int best = -1; float bd = 9, bx = 0, by = 0;
    for (int i = 0; i < OV_N; i++) { const ov_ctl *k = &OV_CTLS[i]; if (k->kind != OV_BUTTON || ov_off(k) || dm_overlay_hidden(dm_overlay_layout(), i)) continue;
        float b[4]; ov_box(k, W, H, b); if (b[2] <= 0 || b[3] <= 0) continue; float dx = (x - b[0]) / b[2], dy = (y - b[1]) / b[3], d = hypotf(dx, dy); if (d < bd) { bd = d; best = i; bx = dx; by = dy; } }
    if (best >= 0 && bd < 2.5f) { lines++; LOG("[c3tocco] a tap that found no key: nearest %s, %+.2f %+.2f of its half size", OV_CTLS[best].name, bx, by); }
}
static void touch_event(const struct dm_front_input *in) {
    atomic_store(&g_c3_tch_t, mono_ns()); atomic_store(&g_c3_tch_n, in->action == AMOTION_EVENT_ACTION_UP || in->action == AMOTION_EVENT_ACTION_CANCEL ? 0 : 1);
    ANativeWindow *w = phone_window(); float W = w ? (float)ANativeWindow_getWidth(w) : 1, H = w ? (float)ANativeWindow_getHeight(w) : 1;
    if (atomic_load(&g_tx_on)) { tx_touch(in, W, H); return; }   // the text entry's keys
    if (atomic_load(&g_menu)) { if (atomic_load(&g_edit)) ed_touch(in, W, H); else if (atomic_load(&g_sp_on)) sp_touch(in, W, H); else menu_touch(in, W, H); return; }
    int act = in->action, ai = in->action_pointer; if (act == AMOTION_EVENT_ACTION_MOVE) tocco_moves();
    int pc = in->pointers;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        int i = act == AMOTION_EVENT_ACTION_DOWN ? 0 : ai, id = in->p[i].id & 31;
        // the first finger down: no other is, so every pointer's control is stale (a lift the text entry took, tx_touch), which zone_stick would read as a held stick
        if (act == AMOTION_EVENT_ACTION_DOWN) { for (int k = 0; k < 32; k++) g_ptr_ctl[k] = 0; g_use_id = -1; g_back_id = -1; g_bk_id = -1; atomic_store(&g_bk_lit, -1); c3_wheel_reset(); g_hub_id = -1; atomic_store(&g_hub_item, -1); }
        int c = ctl_at(in->p[i].x, in->p[i].y, W, H), lk = c >= 0 && dm_is_c3() && atomic_load(&g_cset) == 0 && ov_c3_lock_ctl(OV_CTLS) == c; if (lk) c = -1;   // (c3sparolucch1) the fire key is the padlock now: Y, as the finger holds it
        if (!lk && c < 0 && atomic_load(&g_cset) == 0 && dm_c3_ctx_mask() == ~0u) {   // (c3wheelhit1) the user: a swipe started just off the wheel turned the view. The wheel takes a
            // touch up to DM_C3_WHEEL_HIT (default 1.8) times its half size from its centre, as far as the cross's small icons reach, when no other control has it
            static float wk = 0; if (wk <= 0) { const char *e = getenv("DM_C3_WHEEL_HIT"); wk = e && atof(e) > 0 ? (float)atof(e) : 1.8f; }
            int wi = we_wheel_ctl(); if (wi >= 0 && !ov_off(&OV_CTLS[wi]) && !dm_overlay_hidden(dm_overlay_layout(), wi)) { float wb[4]; ov_box(&OV_CTLS[wi], W, H, wb);
                if (hypotf(in->p[i].x - wb[0], in->p[i].y - wb[1]) < fmaxf(wb[2], wb[3]) * wk) c = wi; }
        }
        int bk = 0; if (!lk && c < 0 && c3_back_on()) { float o[3]; ov_c3_back_box(W, H, o); if (hypotf(in->p[i].x - o[0], in->p[i].y - o[1]) < o[2]) { g_back_id = id; bk = 1; g_back_moved = 0; g_back_x0 = in->p[i].x; g_back_y0 = in->p[i].y; g_back_gx = o[0] - in->p[i].x; g_back_gy = o[1] - in->p[i].y; dm_haptics_android_tap(); } }   // nx2arm-c3: the back key (nothing else under it)
        int hub = lk ? 0 : c3_hub_down(id, in->p[i].x, in->p[i].y, W, H, c); if (hub) c = -1;   // (patch-c3hub1) on one of the gear's icons: nothing else's
        uint64_t pr = !lk && c < 0 && !hub && !bk ? c3_suit_row(in->p[i].x, in->p[i].y, W, H) : 0;   // (c3righe1)
        uint64_t pb = lk ? DM_BTN_Y : c < 0 && !hub && !bk && !pr ? c3_pop_hit(in->p[i].x, in->p[i].y, W, H) : 0;   // (patch-c3use1 / c3use6)
        if (!hub && !bk && !pb) { float r3[3]; int dm_c3_r3left(float, float, float *) __attribute__((weak));   // (c3giro1) the bow asks R3: its key by the left stick
            if (dm_c3_r3left && dm_c3_r3left(W, H, r3) && hypotf(in->p[i].x - r3[0], in->p[i].y - r3[1]) < r3[2] * 1.3f) { c = -1; pb = DM_BTN_RS; static int nr; if (nr++ < 100) LOG("[c3r3] the bow: R3 by the left stick"); } }
        if (c < 0 && !hub && !bk && !pb && dm_c3_ctx_mask() == ~0u) for (int z = 0; z < OV_N; z++) if (OV_CTLS[z].kind == OV_BUTTON && OV_CTLS[z].btn == DM_BTN_ZR && !ov_off(&OV_CTLS[z])) {   // (c3giro1, diagnostic) a touch near fire that took nothing
            float zb[4]; ov_box(&OV_CTLS[z], W, H, zb); float d = hypotf(in->p[i].x - zb[0], in->p[i].y - zb[1]) / zb[2];
            if (d < 1.8f) { static int nm; if (nm++ < 300) LOG("[c3miss] a touch near fire missed it: %.2f radii (dx %+.2f dy %+.2f)", d, (in->p[i].x - zb[0]) / zb[2], (in->p[i].y - zb[1]) / zb[2]); } break; }
        if (pr) { g_use_id = id; g_use_btn = pr; dm_haptics_android_tap(); }
        else if (pb) { g_use_id = id; g_use_btn = pb; int dm_c3_use_state(void), dm_c3_grab_state(void), us = dm_c3_use_state(); if (pb == DM_BTN_Y && !atomic_load(&g_pads) && (c3_hand_there() || (!us && !dm_c3_grab_state()))) { g_use_btn = 0; c3_hand_tap(); }   // (c3mano2)
            else if (c3_pop_hold_ms() && dm_c3_use_state() != 3) c3_pulse((uint32_t)pb, c3_pop_hold_ms()); }   // (patch-c3icon5) held long enough for "use"; (c3pop3) not VIOLA: the hacking minigame wants quick taps
        else if (c < 0 && !hub && !bk) c = zone_stick(id, in->p[i].x, in->p[i].y, W, H);
        if (c >= 0 && c3_mapkey_is(&OV_CTLS[c])) { float mk[4]; if (c3_maptap(mk)) dm_haptics_android_tap(); }   // (c3hud3) the map key buzzes as the other keys
        g_ptr_ctl[id] = c + 1;
        g_ptr_origin[id][0] = in->p[i].x; g_ptr_origin[id][1] = in->p[i].y;
        g_dt_down[id] = mono_ns();   // (patch-c3run10: doppio tocco = salto)
        g_jc[id] = 0; g_zs[id] = 0; g_zm[id] = 0; g_zr_on[id] = 0; g_ps[id] = 0; g_ps_out[id] = 0;
        if (c < 0 && dm_c3_jcswipe_on()) for (int q = 0; q < OV_N; q++) if (OV_CTLS[q].kind == OV_BUTTON && OV_CTLS[q].btn == DM_BTN_B && !ov_off(&OV_CTLS[q])) {   // (c3unico1, diagnostic) a touch that just missed the one jump / crouch key
            float jb[4]; ov_box(&OV_CTLS[q], W, H, jb); float ex = (in->p[i].x - jb[0]) / jb[2], ey = (in->p[i].y - jb[1]) / jb[2]; static int nm;
            if (fabsf(ex) < 3.f && fabsf(ey) < 3.5f && nm++ < 200) LOG("[c3unico] missed: %+.2f %+.2f of the key", ex, ey); break; }
        if (c < 0 && id != g_use_id && !hub && !dm_c3_car_pad() && tl_on() && in->p[i].x > W * 0.5f && c3_opt(&g_c3_dtap, "DM_C3_DTAP_JUMP") && g_dt_down[id] - g_tap_up_t < 300000000 &&
            hypotf(in->p[i].x - g_tap_x, in->p[i].y - g_tap_y) < H * 0.12f) { g_jump_id = id; g_tap_up_t = 0; }
        if (c >= 0 && OV_CTLS[c].kind == OV_MENU) { atomic_store(&g_menu_t, mono_ns()); dm_haptics_android_tap(); menu_grab(id, &OV_CTLS[c], in->p[i].x, in->p[i].y, W, H); }
        if (!atomic_exchange(&g_overlay, 1) && !atomic_load(&g_pads)) dm_haptics_android_device(-1);   // keep vibration on a used controller that is still attached
    }
    uint64_t btn = 0, pop = 0; int32_t lx = 0, ly = 0, rx = 0, ry = 0; float kn[2][2] = {{0, 0}, {0, 0}}, at[2][2] = {{-1, -1}, {-1, -1}}; int open = 0, held[2] = {0, 0}; int zmv = 0; float zmx = 0, zmy = 0;
    dm_touch t[16]; int n = 0;
    float tlx = 0, tly = 0; int tlo = tl_on();
    static int g_run = 0;   // left stick pushed all the way forward = L3 (sprint), with a little hysteresis
    float pic[4] = {0, 0, 1, 1}; if (dm_picture_rect) dm_picture_rect(pic); if (pic[2] <= 0 || pic[3] <= 0) pic[2] = pic[3] = 1;   // gfx_vk_present.c: the picture inside the window
    int r_right = 1; for (int z = 0; z < OV_N; z++) if (OV_CTLS[z].kind == OV_BUTTON && OV_CTLS[z].btn == DM_BTN_R) { float rb[4]; ov_box(&OV_CTLS[z], W, H, rb); r_right = rb[0] > W * 0.5f; break; }   // (c3rvista1)
    for (int i = 0; i < pc; i++) {
        int id = in->p[i].id & 31;
        int lifted = act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL || (act == AMOTION_EVENT_ACTION_POINTER_UP && i == ai);
        float x = in->p[i].x, y = in->p[i].y;
        int c = g_ptr_ctl[id] - 1;
        if (lifted) {
            if (c >= 0 && c3_jcswipe() && atomic_load(&g_cset) == 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_B && g_jc[id] == 0 && act != AMOTION_EVENT_ACTION_CANCEL) {   // a short tap: a jump press;
                float jb[4]; ov_box(&OV_CTLS[c], W, H, jb); { static int nt; if (nt++ < 300) LOG("[c3unico] %s: lifted after %d ms, down %.2f, touched at %+.2f %+.2f of the key", (y - g_ptr_origin[id][1]) / jb[2] > 0.15f ? "crouch (short)" : "jump (tap)", (int)((mono_ns() - g_dt_down[id]) / 1000000), (y - g_ptr_origin[id][1]) / jb[2], (g_ptr_origin[id][0] - jb[0]) / jb[2], (g_ptr_origin[id][1] - jb[1]) / jb[2]); }
                c3_pulse((uint32_t)((y - g_ptr_origin[id][1]) / jb[2] > 0.15f ? DM_BTN_A : DM_BTN_B), 90); }   // (c3giro1) a short swipe down lifted early: a crouch, not a jump
            if (c >= 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_ZR) { atomic_store(&g_zr_prog, 0); g_zr_on[id] = 0; }
            if (c >= 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_ZL) { atomic_store(&g_zl_t0, 0); atomic_store(&g_zl_sel, -1); }
            if (c >= 0 && c3_zlswipe() && atomic_load(&g_cset) == 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_ZL && g_zs[id] == 0 && act != AMOTION_EVENT_ACTION_CANCEL) { if (dm_c3_sw(C3SW_ZL) && !c3_det()) { g_zl_latched = !g_zl_latched; static int nz; if (nz++ < 200) LOG("[c3zl] tap: the aim %s", g_zl_latched ? "on" : "off"); } else { g_zl_latched = 0; c3_pulse((uint32_t)DM_BTN_ZL, 90); } }   // (c3det1) the detonator in hand: a tap is one press (it fires the charges), the aim switch stays off   // a short tap: an aim press (in the switch mode: the switch flips)
            if (c >= 0 && OV_CTLS[c].kind == OV_MENU) {   // a tap opens the menu; a drag leaves the button where it is
                atomic_store(&g_menu_t, 0);
                if (id == g_drag.id && g_drag.moved) { settings_save(); float mx = 0, my = 0, ms; dm_overlay_custom(dm_overlay_layout(), c, &mx, &my, &ms); LOG("[overlay] menu button moved to %.3f, %.3f", mx, my); }
                else if (act != AMOTION_EVENT_ACTION_CANCEL && !c3_hub_tap()) open = 1;   // (patch-c3hub1: in play the gear opens its row)
                if (id == g_drag.id) g_drag.id = -1;
            }
            if (id == g_bk_id) (void)c3_bowkey_touch(id, c, x, y, W, H, 1, act == AMOTION_EVENT_ACTION_CANCEL);   // (c3frecce2)
            if (c >= 0 && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_C3_BTN_WHEEL) c3_wheel_touch(id, x, y, H, 1, act == AMOTION_EVENT_ACTION_CANCEL);   // (patch-c3wheel1)
            if (id == g_hub_id) { if (c3_hub_up(x, y, W, H, act == AMOTION_EVENT_ACTION_CANCEL)) open = 1; }   // (patch-c3hub1)
            else if (id == g_back_id) { if (g_back_moved) settings_save(); else if (act != AMOTION_EVENT_ACTION_CANCEL) c3_pulse(DM_BTN_B, 120); g_back_id = -1; }   // nx2arm-c3: a tap presses B; a drag saved its place
            else if (id == g_use_id) g_use_id = -1;   // (patch-c3use1)
            else if (id == g_jump_id) g_jump_id = -1;   // (patch-c3run10)
            else if (c < 0 && tlo && g_ptr_origin[id][0] > W * 0.5f && mono_ns() - g_dt_down[id] < 220000000 && hypotf(x - g_ptr_origin[id][0], y - g_ptr_origin[id][1]) < H * 0.03f) { g_tap_up_t = mono_ns(); g_tap_x = x; g_tap_y = y; if (atomic_load(&g_cset) == 0 && dm_c3_ctx_mask() == ~0u && hypotf(x - g_ptr_origin[id][0], y - g_ptr_origin[id][1]) < H * 0.012f) tocco_dead(x, y, W, H); }
            g_ptr_ctl[id] = 0; g_tl_live[id] = 0; continue;
        }
        if (id == g_hub_id) continue;   // (patch-c3hub1) on the gear's row
        if (id == g_back_id) {   // nx2arm-c3: the back key follows the finger once it moved past the slop (kept whole on the screen)
            if (!g_back_moved && hypotf(x - g_back_x0, y - g_back_y0) > OV_DRAG_SLOP * H) g_back_moved = 1;
            if (g_back_moved) { float r = H * 0.075f, nx = fminf(fmaxf(x + g_back_gx, r), W - r), ny = fminf(fmaxf(y + g_back_gy, r), H - r);
                atomic_store(&g_back_fx, (int)(nx / W * 10000)); atomic_store(&g_back_fy, (int)(ny / H * 10000)); }
            continue; }
        if (id == g_use_id) { pop |= g_use_btn; continue; }   // (patch-c3use1: il tasto USA / PRENDI e' Y per il gioco, AFFERRA R3; c3use9: added after, not drawn on Y)
        if (id == g_jump_id) btn |= DM_BTN_B;   // (patch-c3run10: il secondo tocco tiene premuto il salto)
        // patch-c3run5 (NxBridge): con DM_TLOOK il dito della visuale (meta' destra, fuori dai tasti) gira solo la visuale e non tocca anche lo schermo del gioco
        int zrdead = 0;   // (c3zrsw2) the finger still inside the aim ring does not turn the view (it only fires), so sliding out does not lift it
        if (c >= 0 && c3_zrswipe() && OV_CTLS[c].kind == OV_BUTTON && OV_CTLS[c].btn == DM_BTN_ZR && atomic_load(&g_cset) == 0 && !g_zr_on[id]) { float zb[4]; ov_box(&OV_CTLS[c], W, H, zb); zrdead = hypotf(x - zb[0], y - zb[1]) / zb[2] < dm_c3_zr_r(); }
        int look = c < 0 && (x > W * 0.5f || g_ptr_origin[id][0] > W * 0.5f);   // (c3tocco1) a finger that went down for the view keeps turning it past the middle of the screen, until it lifts: it stopped there
        if (tlo && !zrdead && (look || (c >= 0 && OV_CTLS[c].kind == OV_BUTTON && ((OV_CTLS[c].btn & DM_BTN_ZR) || ((OV_CTLS[c].btn & DM_BTN_R) && r_right))))) tl_add(id, x, y, &tlx, &tly);   // (c3rvista1) the cloak's key turns the view only from the right half, where the view's thumb is
        // (c3salto2) the user: as in other shooters, the finger that jumps turns the view too while it stays down (the jump key apart from the crouch's, in play, in the right half)
        else if (tlo && !zrdead && c >= 0 && OV_CTLS[c].kind == OV_BUTTON && (OV_CTLS[c].btn & DM_BTN_B) && dm_is_c3() && atomic_load(&g_cset) == 0 && g_ptr_origin[id][0] > W * 0.5f && !c3_jcswipe()) tl_add(id, x, y, &tlx, &tly);
        if ((c < 0 || OV_CTLS[c].kind == OV_STICK_L || OV_CTLS[c].kind == OV_STICK_R) && c3_popswipe() && !g_ps[id] && atomic_load(&g_cset) == 0) {   // slid over the hand (c3swipe5: also a finger the floating stick took)
            uint64_t pb = c3_grab_hit(x, y, W, H);
            if (!pb) {   // (c3swipe7) the silent kill / kick has no hand now: its R3 button lights; a finger sliding over the lit R3 button does it
                uint32_t dm_c3_hint_mask(void);
                int dm_c3_silent_key(void) __attribute__((weak));   // (c3silenzio2) the silent kill on the melee key: only a press, not a finger that slides over it from the stick
                if ((dm_c3_hint_mask() & DM_BTN_RS) && !(dm_c3_silent_key && dm_c3_silent_key())) for (int q = 0; q < OV_N; q++) if (OV_CTLS[q].kind == OV_BUTTON && OV_CTLS[q].btn == DM_BTN_RS && !ov_off(&OV_CTLS[q])) {
                    float bb[4]; ov_box(&OV_CTLS[q], W, H, bb); if (hypotf(x - bb[0], y - bb[1]) < bb[2] * 1.3f) pb = DM_BTN_RS; break; }
            }
            uint32_t dm_c3_hint_mask(void); int dm_c3_grab_state(void);
            if (!c3_popswipe_ok(id, dm_c3_grab_state() || (dm_c3_hint_mask() & DM_BTN_RS), pb != 0, mono_ns())) pb = 0;   // (c3presa2)
            if (pb) { int dm_c3_use_state(void); g_ps[id] = 1; if (pb == DM_BTN_Y && !atomic_load(&g_pads) && c3_hand_there()) c3_hand_tap(); else { dm_haptics_android_tap(); if (c3_pop_hold_ms() && dm_c3_use_state() != 3) c3_pulse((uint32_t)pb, c3_pop_hold_ms()); else c3_pulse((uint32_t)pb, 120); } LOG("[c3pop] swipe over the hand"); }
        }
        if (c < 0) { if (n < 16 && !(tlo && look)) { t[n].id = (uint32_t)id & 15; t[n].x = (x / W - pic[0]) / pic[2]; t[n].y = (y / H - pic[1]) / pic[3]; n++; } continue; }   // relative to the game's picture
        const ov_ctl *k = &OV_CTLS[c];
        if (k->kind == OV_MENU) { if (id == g_drag.id) menu_drag(k, x, y, W, H); continue; }
        if (c3_bowkey_touch(id, c, x, y, W, H, 0, 0)) continue;   // (c3frecce2)
        if (k->kind == OV_BUTTON && k->btn == DM_C3_BTN_WHEEL) { c3_wheel_touch(id, x, y, H, 0, 0); continue; }   // (patch-c3wheel1) not the game's button
        float b[4]; ov_box(k, W, H, b);
        float dx = (x - b[0]) / b[2], dy = (y - b[1]) / b[2], m = sqrtf(dx * dx + dy * dy);   // in the control's half widths (a stick's or the d-pad's radius)
        if (k->kind == OV_BUTTON && k->btn == DM_BTN_ZR && c3_zrswipe() && atomic_load(&g_cset) == 0) {   // nx2arm-c3: fire button: pushed up = aim on
            btn |= DM_BTN_ZR;
            // (c3zrsw2) like the run: out of the ring round the fire button, in ANY direction = aim held; back inside (a little margin) = aim off. No state kept: the aim is where the finger is
            float thr = dm_c3_zr_r(), dd = hypotf(x - b[0], y - b[1]) / b[2];
            if (!g_zr_on[id] && dd > thr) { g_zr_on[id] = 1; dm_haptics_android_tap(); LOG("[c3zr] out of the ring (%.2f): aim on", dd); }
            else if (g_zr_on[id] && dd < thr * 0.85f) { g_zr_on[id] = 0; LOG("[c3zr] back in the ring (%.2f): aim off", dd); }
            atomic_store(&g_zr_prog, g_zr_on[id] ? 100 : (int)(fminf(dd / thr, 1.f) * 99));
            if (g_zr_on[id]) btn |= DM_BTN_ZL;
        } else if (k->kind == OV_BUTTON && k->btn == DM_BTN_ZL && c3_zlswipe() && atomic_load(&g_cset) == 0) {   // nx2arm-c3: aim button: swipe = the wheel's action in that direction
            if (!atomic_load(&g_zl_t0)) { atomic_store(&g_zl_t0, g_dt_down[id]); atomic_store(&g_zl_sel, -1); }
            static unsigned zlms = 0; if (!zlms) { const char *e = getenv("DM_C3_JC_MS"); zlms = e && atoi(e) > 0 ? (unsigned)atoi(e) : 100; }
            if (g_zs[id] == 0) {
                // (c3mirino4) the aim button has NO swipe any more: a short tap is the aim press (or the switch), a longer hold is the held aim
                if (mono_ns() - g_dt_down[id] >= (int64_t)zlms * 1000000 || (dm_c3_sw(C3SW_ZL) && !c3_det())) g_zs[id] = 1;   // (c3tocco1) the switch turns as the finger goes down: it waited for the finger to lift, or for 100 ms, from when a swipe could start here
                else btn |= DM_BTN_ZL;   // (c3zl1) the held aim (the switch off): pressed at once, not after the tap/hold wait; a short tap still gets its 90 ms pulse on lift
            }
            if (c3_aim_move() > 0 && !dm_c3_sw(C3SW_ZL) && !c3_det() && b[0] < W * 0.5f) {   // (c3miramuovi1)
                float mx = x - g_ptr_origin[id][0], my = y - g_ptr_origin[id][1];
                if (!g_zm[id] && hypotf(mx, my) >= c3_aim_move() * H) { g_zm[id] = 1; g_zs[id] = 1; static int nm; if (nm++ < 100) LOG("[c3mira] the aim's finger moves too"); }
                if (g_zm[id]) { zmv = 1; zmx = mx; zmy = my; }
            }
            if (g_zs[id] == 1) btn |= DM_BTN_ZL;
        } else         if (k->kind == OV_BUTTON && k->btn == DM_BTN_B && c3_jcswipe() && atomic_load(&g_cset) == 0) {   // nx2arm-c3: jump button: swipe down = crouch
            static unsigned jcms = 0; if (!jcms) { const char *e = getenv("DM_C3_JC_MS"); jcms = e && atoi(e) > 0 ? (unsigned)atoi(e) : 130; }   // (c3giro1) 180 ms (was 100: a slow swipe down jumped); (c3tocco1) 130: the finger that is already going down waits longer by itself, below
            static float jcd = 0; if (jcd <= 0) { const char *e = getenv("DM_C3_JC_DOWN"); jcd = e && atof(e) > 0 ? (float)atof(e) : 0.25f; }   // (c3giro1) a third of the button (was half); (c3tocco1) a quarter, and up less still: a tap and a swipe up are the same jump. Swipes up jumped 90 ms after the touch (45 in the logs), of which half was the finger's way to the third
            if (g_jc[id] == 0) { if ((y - g_ptr_origin[id][1]) / b[2] > jcd) g_jc[id] = 2; else if ((y - g_ptr_origin[id][1]) / b[2] < -jcd * 0.6f) g_jc[id] = 1;   /* (c3unico2) a swipe up jumps at once: it waited for the 180 ms (logs 012547, 013341: every one of 45 swipes up) */ else { int64_t el = mono_ns() - g_dt_down[id]; float dn = (y - g_ptr_origin[id][1]) / b[2];
                if (el >= (int64_t)jcms * 1000000 && (dn < 0.05f || el >= 400000000)) g_jc[id] = 1; }   // (c3unico1) a finger already going down gets up to 0.4 s: a slow swipe jumped; one that stays still jumps when the wait is over
                if (g_jc[id]) { static int nj; if (nj++ < 300) LOG("[c3unico] %s: %d ms, down %.2f, touched at %+.2f %+.2f of the key", g_jc[id] == 2 ? "crouch" : "jump (held)", (int)((mono_ns() - g_dt_down[id]) / 1000000), (y - g_ptr_origin[id][1]) / b[2], (g_ptr_origin[id][0] - b[0]) / b[2], (g_ptr_origin[id][1] - b[1]) / b[2]); } }
            if (g_jc[id] == 1) btn |= DM_BTN_B; else if (g_jc[id] == 2) btn |= DM_BTN_A;
        } else if (k->kind == OV_BUTTON) btn |= ov_button_bits(OV_CTLS, k, x, y, W, H);
        else if (k->kind == OV_DPAD) {
            if (m > 0.25f) { float a = atan2f(dy, dx); int s = (int)lroundf(a / (3.14159265f / 4)) & 7;   // 8 directions, 0 = right, clockwise (y grows downward)
                static const uint64_t dir[8] = {DM_BTN_RIGHT, DM_BTN_RIGHT | DM_BTN_DOWN, DM_BTN_DOWN, DM_BTN_DOWN | DM_BTN_LEFT, DM_BTN_LEFT, DM_BTN_LEFT | DM_BTN_UP, DM_BTN_UP, DM_BTN_UP | DM_BTN_RIGHT};
                btn |= dir[s]; }
        } else {
            float ox = fminf(fmaxf(g_ptr_origin[id][0], b[2]), W - b[2]);
            float oy = fminf(fmaxf(g_ptr_origin[id][1], b[2]), H - b[2]);
            static int sfix = -1; if (sfix < 0) { const char *e = getenv("DM_C3_STICKFIX"); sfix = !(e && !strcmp(e, "0")); }   // (patch-c3sf1) left stick: neutral = the drawn circle's centre, not where the finger went down
            if (sfix && k->kind == OV_STICK_L) { ox = b[0]; oy = b[1]; }
            if (k->kind == OV_STICK_L) c3_left_stick(x - ox, y - oy, b[2], &dx, &dy); else ov_touch_stick(x - ox, y - oy, b[2], 1, &dx, &dy);
            if (atomic_load(&g_set_zone)) { at[k->kind == OV_STICK_R][0] = ox / W; at[k->kind == OV_STICK_R][1] = oy / H; }   // the stick drawn where the finger went down
            kn[k->kind == OV_STICK_R][0] = dx; kn[k->kind == OV_STICK_R][1] = dy; held[k->kind == OV_STICK_R] = 1;   // the knob shows the output
            int32_t sx = (int32_t)(dx * DM_STICK_MAX), sy = (int32_t)(-dy * DM_STICK_MAX);
            if (k->kind == OV_STICK_L) { lx = sx; ly = sy; } else { rx = sx; ry = sy; }
            if (k->kind == OV_STICK_L) {   // sprint: the finger's raw travel forward, in stick radii (the stick's own output saturates earlier)
                float run_at = (float)dm_c3_run_pct() / 100.0f;   // (c3corsa1) the Run distance slider, live
                float fw = -(y - oy) / b[2]; if (fw > run_at) g_run = 1; else if (fw < run_at * 0.85f) g_run = 0; if (dm_c3_car_pad()) g_run = 0; /* (c3auto) in a vehicle L3 is the boost, a key of its own */ if (g_run) btn |= DM_BTN_LS; }
        }
    }
    if (!held[0]) g_run = 0;
    if (zmv && !held[0]) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_STICK_L) {   // (c3miramuovi1) as the stick itself, with its own radius; never the run
        float b[4], dx, dy; ov_box(&OV_CTLS[i], W, H, b); c3_left_stick(zmx, zmy, b[2], &dx, &dy);
        kn[0][0] = dx; kn[0][1] = dy; held[0] = 1; lx = (int32_t)(dx * DM_STICK_MAX); ly = (int32_t)(-dy * DM_STICK_MAX); break; }
    atomic_store(&g_c3_run, g_run);   // (patch-c3skin3)
    if (c3_det() && g_zl_latched) { g_zl_latched = 0; LOG("[c3det] detonator in hand: aim switch off"); }   // (c3det1) the detonator: the aim button is a plain button (it fires the charges)
    if (g_zl_latched && dm_c3_car_pad()) g_zl_latched = 0;   // (c3auto) ZL is the brake there: held, never a switch
    if (g_zl_latched && dm_c3_ctx_mask() != ~0u) { g_zl_latched = 0; LOG("[c3zl] aim off: a menu"); }   // (c3zlmenu1) ZL in a menu (the map's zoom) flipped the aim switch: back in play the aim was on by itself (log 212921, 568 s)
    (void)g_c3_zltog; if (dm_c3_sw(C3SW_ZL) && !c3_det() && !dm_c3_car_pad() && dm_c3_ctx_mask() == ~0u) {   // (patch-c3run10: mira a interruttore; nx2arm-c3: the Crysis tab's switch, live)
        static int raw_prev; int raw = (btn & DM_BTN_ZL) != 0 && !zr_hold();
        if (raw && !raw_prev) { int dm_c3_hp(void); int was = g_zl_latched; g_zl_latched = !g_zl_latched;
            static int zn; if (zn++ < 400) LOG("[c3zl] tap: latch %d -> %d (run %d, hp %d)", was, g_zl_latched, (int)g_run, dm_c3_hp()); }   // (c3zldiag1) one line per press of the aim button, to tell a double tap from a stale latch
        raw_prev = raw; if (g_run && !c3_aimwins()) g_zl_latched = 0;
        if ((btn & DM_BTN_MINUS) && dm_c3_ctx_mask() == ~0u && g_zl_latched) { g_zl_latched = 0; LOG("[c3zl] weapon menu (−): aim off first"); }   // (c3wmzl1) aiming, − opened the suit menu
        {   // (patch-c3zoom1) the aim switch goes off when the weapon changes or a reload finishes (the game drops the zoom itself; with the switch held it came back). DM_C3_ZL_RELOADOFF=0: not
            static int pwp = -1, pcl = -1, off = -1; int cl, sz, rs, wp; int dm_c3_ammo(int *, int *, int *, int *) __attribute__((weak));
            if (off < 0) { const char *e = getenv("DM_C3_ZL_RELOADOFF"); off = e && atoi(e); }   // (c3aim1) off: the aim stays through a reload until the player takes it off. Looked at only when a touch came, it went off at the first move after the reload, and a tap meant to take it off put it back on (logs 223840, 231334)
           
            if (off && dm_c3_ammo && dm_c3_ammo(&cl, &sz, &rs, &wp)) {
                if (g_zl_latched && pwp >= 0 && ((wp != pwp) || (sz > 0 && pcl >= 0 && cl > pcl))) { g_zl_latched = 0; LOG("[c3zl] aim off: %s", wp != pwp ? "weapon changed" : "reload done"); }
                pwp = wp; pcl = cl;
            }
        }
        {   // (patch-c3bow1/bow2) the bow: the arrow shot (ZR let go while aiming) takes the aim off too, 0.2 s later, from a thread (no touch may come after the
            // release: bow1 waited for the next one and never did it). DM_C3_BOW_AIMOFF=0: not
            static int zr_prev; int zr = (btn & DM_BTN_ZR) != 0; int dm_c3_bow_now(void) __attribute__((weak));
            static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_BOW_AIMOFF"); on = !(e && !atoi(e)); }
            if (atomic_exchange(&g_bow_unlatch, 0)) g_zl_latched = 0;
            if (zr_prev && !zr && g_zl_latched && on && dm_c3_sw(C3SW_BOW) && dm_c3_bow_now) {
                int bow = dm_c3_bow_now() == 1; if (bow) { pthread_t t; if (!pthread_create(&t, NULL, c3_bow_aimoff, NULL)) pthread_detach(t); }
                static char was[96]; char now[96], nm[48] = "", wn[32] = ""; void dm_c3_ammo_name(char *, int) __attribute__((weak)), dm_c3_weapon_name(char *, int) __attribute__((weak));   // (c3arco1) a line each time the weapon is another one
                if (dm_c3_ammo_name) dm_c3_ammo_name(nm, sizeof nm); if (dm_c3_weapon_name) dm_c3_weapon_name(wn, sizeof wn); snprintf(now, sizeof now, "'%s' with '%s': %s", wn, nm, bow ? "the bow, the aim goes off" : "not the bow");
                static int nw; if (strcmp(now, was) && nw < 60) { nw++; memcpy(was, now, sizeof was); LOG("[c3bow] fire let go while aiming, %s", now); } }
            zr_prev = zr;
        }
        btn = (btn & ~(uint64_t)DM_BTN_ZL) | ((g_zl_latched || zr_hold()) ? (uint64_t)DM_BTN_ZL : 0); }   // (c3zrsw3) the aim held by sliding out of the ring is not dropped by the switch's own state
    if (g_run && (btn & DM_BTN_ZL) && c3_aimwins() && !c3_det() && dm_c3_ctx_mask() == ~0u) { g_run = 0; btn &= ~(uint64_t)DM_BTN_LS; atomic_store(&g_c3_run, 0); }   // (c3aim1) aiming, the stick pushed all the way walks: the run no longer takes the aim off, and a tap on the aim while running aims
    if ((btn & DM_BTN_MINUS) && dm_c3_ctx_mask() == ~0u) btn &= ~(uint64_t)DM_BTN_ZL;   // (c3wmzl1) − with the aim held (not the switch): the aim let go, else the game opens the suit menu
    {   // (c3tuta3) the suit's menu asks before it unlocks a module: the way back is B (cancel) there, - (close the menu) elsewhere; as it was when the finger went down
        static int was, asb; int dn = (btn & DM_BTN_MINUS) != 0; if (dn && !was) asb = dm_c3_suit_popup && dm_c3_suit_popup() == 1; was = dn;
        if (dn && asb) btn = (btn & ~(uint64_t)DM_BTN_MINUS) | DM_BTN_B; }
    {   // (patch-c3act1) the action buttons are not the game's: out of btn, played on their touch
        static uint64_t prev_mac; uint64_t mac = btn & DM_C3_MACROS, md = mac & ~prev_mac; prev_mac = mac; btn &= ~(uint64_t)(DM_C3_MACROS | DM_C3_BTN_USE);
        static uint64_t prev_minus; uint64_t mi = btn & DM_BTN_MINUS, mdown = mi & ~prev_minus; prev_minus = mi;
        if (atomic_load(&g_c3_wm)) { btn &= ~(uint64_t)DM_BTN_MINUS; if (mdown && !(md & DM_C3_BTN_WEAPONMENU)) c3_wm_set(0); }   // − held by the patch: touching − lets it go
        if (md) { if (!atomic_load(&g_pads)) c3_macro_down(md); dm_haptics_android_tap(); uint32_t dm_c3_hint_pressed(uint32_t); (void)dm_c3_hint_pressed((uint32_t)md); }   // (c3act2: its light goes out)
    }
    uint64_t shown = btn;   // (patch-c3use9) the pop-up's button goes to the game but does not light the gamepad's own button
    {   // (patch-c3act2) in play the d-pad's Up is the visor only: a short press however long the finger stays (holding it was night vision: NANOVISIONE does that). DM_C3_UP_TAP=0: as before
        static uint64_t prev_up; uint64_t up = btn & DM_BTN_UP, ud = up & ~prev_up; prev_up = up;
        if (up && dm_c3_ctx_mask() == ~0u && c3_up_tap()) { btn &= ~(uint64_t)DM_BTN_UP; if (ud && !atomic_load(&g_pads)) c3_visor_tap(); }
    }
    {   // (c3ricarica2) the user: the reload key on its own. In play it gives a short Y however long the finger stays, so it never picks up a weapon or grabs somebody by mistake: the hand does that.
        // Decided as the finger goes down. A controller's Y is not touched. DM_C3_RELOAD_ONLY=0: as before
        int dm_c3_y_reload(void) __attribute__((weak)); static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_RELOAD_ONLY"); en = !(e && !atoi(e)); }
        static uint64_t prev_y; static int only; uint64_t y = btn & DM_BTN_Y, yd = y & ~prev_y; prev_y = y;
        if (yd) { only = en && dm_is_c3() && dm_c3_y_reload && !atomic_load(&g_pads) && dm_c3_y_reload(); if (only) { c3_pulse(DM_BTN_Y, 150); dm_haptics_android_tap(); }
            static int n; if (n++ < 200) LOG("[c3reload] the key: %s", only ? "reload only" : "Y as it is held"); }
        if (y && only) btn &= ~(uint64_t)DM_BTN_Y;
    }
    btn = c3_pc_weapon(c3_pc_arrows(btn));   // (c3pc4, c3tocco2)
    btn |= pop;
    uint64_t previous = atomic_exchange(&g_touch_btn, btn);
    uint64_t down = btn & ~previous, up = previous & ~btn; int64_t now = mono_ns(); if (down) c3_det_keys(down);
    c3_tapmin(down, up, now);   // (c3tapmin1) before the game gets the key let go
    { static uint64_t prev_shown; uint64_t sd = shown & ~prev_shown, su = prev_shown & ~shown; prev_shown = shown;
      for (int b = 0; b < 16; b++) { if (sd >> b & 1) atomic_store(&g_press_t[b], now); else if (su >> b & 1) atomic_store(&g_press_t[b], 0); } }
    if ((down & DM_BTN_X) && dm_c3_pc_off && dm_is_c3()) dm_c3_pc_off();   // (c3pc4) the bow or the explosives still waiting for the weapon in hand: the weapon key is the later wish
    // patch-c3run9 (NxBridge): la corsa automatica (L3 da g_run) non vibra mai (il gioco ha gia' le sue vibrazioni); gli altri tasti vibrano come prima
    { uint64_t dn = down; if (g_run) dn &= ~(uint64_t)DM_BTN_LS; if (dn) dm_haptics_android_tap(); }
    { uint32_t dm_c3_hint_pressed(uint32_t); uint32_t ah = down ? dm_c3_hint_pressed((uint32_t)down) : 0;   // (patch-c3hint3: il tasto premuto smette di lampeggiare)
      if (ah && !atomic_load(&g_pads)) c3_autohold(ah); }   // (patch-c3hint6: tieni premuto automatico)
    for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], (int)(kn[s][a] * 10000));
    for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_stick_at[s][a], at[s][0] < 0 ? 0 : 1 + (int)lroundf(at[s][a] * 10000));
    for (int s = 0; s < 2; s++) if (!held[s]) atomic_store(&g_stick_t[s], 0); else if (!atomic_load(&g_stick_t[s])) atomic_store(&g_stick_t[s], now);
    if (tlo && (tlx != 0 || tly != 0)) {   // (patch-c3look1) the angle the movement is worth, g_tl_k rev a pixel; screen frame: x right, y to the top edge, so a finger down = look down
        double ax = (g_tl_invy ? -1.0 : 1.0) * tly * g_tl_k * g_tl_sy, ay = (g_tl_invx ? 1.0 : -1.0) * tlx * g_tl_k;
        {   // the player's sensitivity: its own while aiming (not a vehicle's brake or the C4's key, the same ZL)
            int aim = (btn & DM_BTN_ZL) && dm_c3_ctx_mask() == ~0u && !dm_c3_car_pad() && !c3_det(); double k = c3_sens_k(dm_c3_sens(aim));
            float sh = W < H ? W : H; if (sh > 100) k *= fmax(0.4, fmin(2.5, 1080.0 / sh));   // the turn is by pixels: the same share of the screen turns the view as much on a 720p or 1440p phone as on the 1080p one it was tuned on
            ax *= k; ay *= k; }
        {   int dm_c3_slow_now(void) __attribute__((weak)); if (dm_c3_slow_now && dm_c3_slow_now()) { ax *= 0.5; ay *= 0.5; } }   // (c3lento1) the user: the game slow and the view as fast as ever felt odd
        int dm_c3_dlook_add(double, double, int); int dl = dm_c3_dlook_add(ax, ay, c3_dlook());   // Direct look: the game's own view takes it (c3_cam.c); else the gyroscope
        if (!dl) { pthread_mutex_lock(&g_tl_mu); g_tl_pend[0] += ax; g_tl_pend[1] += ay; pthread_mutex_unlock(&g_tl_mu); }
        atomic_store(&g_tl_last, mono_ns());
        { static int64_t lg_t; static int lg_n; int64_t nw = mono_ns();   // a line every half second while a finger moves, 80 at most: the finger's speed and what the sensor gets
          if (nw - lg_t > 500000000 && lg_n < 80) { lg_t = nw; lg_n++; LOG("[tlook] finger %+.1f %+.1f px -> turn %+.4f %+.4f rev (invx %d invy %d, motion aiming %d)", tlx, tly, ax, ay, g_tl_invx, g_tl_invy, atomic_load(&g_motion_on)); } }
    }
    if (dm_is_c3()) {   // (c3key1) a start that stops at the first page (the language, GitHub issue #1): the keys of the first 30 s from the first key, in every log, tell whether they reach the game
        static int64_t t0; static uint64_t was; static int nk; if (!t0 && btn) t0 = now;
        if (t0 && now - t0 < 30000000000LL && nk < 120) {
            if (btn != was) { nk++; LOG("[c3key] to the game: buttons %#llx (pad set %d, mask %#x)", (unsigned long long)btn, atomic_load(&g_cset), dm_c3_ctx_mask()); }
            if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) { nk++; int c = g_ptr_ctl[in->p[ai].id & 31] - 1; LOG("[c3key] finger on: %s", c >= 0 && c < OV_N ? OV_CTLS[c].name : "no key"); }
        }
        was = btn;
    }
    dm_input_set(btn, lx, ly, rx, ry);
    pthread_mutex_lock(&g_li_mu); g_li_btn = btn; g_li[0] = lx; g_li[1] = ly; g_li[2] = rx; g_li[3] = ry; pthread_mutex_unlock(&g_li_mu);   // (patch-c3bow2: the bow's aim-off thread sends it again without ZL)
    dm_touch_set(t, n);
    if (open) menu_open(-1);
}
static void pad_mark_used(int32_t device, int p) {   // p: the player its input goes to (pad_player)
    g_pad_used = 1;
    atomic_store(&g_pad_in, device);
    // The touch gamepad and the game's rumble are player 1's as the game sees it: player 1's own input, and in a one-player game every player's, which hle_hid.c merges into
    // player 1 (dm_player_seen_as). Another player's input (or a controller's with no player) leaves them as they are: after player 1's controller went, player 1 plays on
    // touch, and player 2's presses used to hide those controls (PR #238 review)
    if (dm_player_seen_as(p) != 0) return;
    atomic_store(&g_overlay, 0);
    dm_haptics_android_device(device);   // the game's rumble goes to player 1's controller
}
// ---- 引导与生命周期的中性入口（front_input.h）：NativeActivity 的壳与 App 的适配层共用 ----
void dm_front_pause(void) { go_background(); dm_perf_gpu_release(); }
void dm_front_resume(void) { go_foreground(); }
void dm_front_focus(int focused) { if (atomic_load(&g_running) && !atomic_load(&g_bg)) dm_focus_set(focused ? 1 : 2); }
void dm_front_destroy(void) { dm_perf_gpu_release(); _exit(0); }   // one game per process
int dm_front_quit_pending(void) { return g_quit; }
void dm_front_window_created(ANativeWindow *w) { pthread_mutex_lock(&g_win_mu); g_win = w; pthread_mutex_unlock(&g_win_mu); }
void dm_front_window_destroyed(void) { pthread_mutex_lock(&g_win_mu); g_win = NULL; pthread_mutex_unlock(&g_win_mu); vk_window_lost(); }
int dm_front_rumble_on(void) { return atomic_load(&g_set_rumble); }

// ---- 裸数据入口（front_input.h）：壳把它们喂进来，核心不做任何平台调用 ----
static int key_data(int32_t src, int32_t device, int32_t k, int32_t action, int32_t repeat) {
    int down = action == AKEY_EVENT_ACTION_DOWN;
    if (k == AKEYCODE_BACK || k == AKEYCODE_BUTTON_MODE || k == AKEYCODE_MENU) {   // the menu, both ways (Back would otherwise finish the activity, and the game with it)
        if (down && repeat == 0) { if (atomic_load(&g_menu)) menu_close(); else menu_open(k == AKEYCODE_BACK ? -1 : 0); }
        return 1;
    }
    uint64_t bit = key_bit(k);
    if (!bit) {   // the rest: the system's. A controller's key nothing maps is logged once, so a new controller's menu key can be found
        static uint8_t seen[64];
        if ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD && down && k >= 0 && k < 512 && !(seen[k >> 3] >> (k & 7) & 1)) {
            seen[k >> 3] |= (uint8_t)(1 << (k & 7)); LOG("[input] controller key %d (device %d): not mapped", k, device); }
        return 0;
    }
    pthread_mutex_lock(&g_slot_mu); int p = pad_player(device, src, down); pthread_mutex_unlock(&g_slot_mu);   // (a release takes no player either)
    if (down) pad_mark_used(device, p);   // a release after a touch must not hide the controls again
    if (atomic_load(&g_menu)) { if (down && repeat == 0) menu_key(bit); return 1; }
    if (p < 0) return 1;
    pthread_mutex_lock(&g_slot_mu);
    if (down) g_btn[p] |= bit; else if (action == AKEY_EVENT_ACTION_UP) g_btn[p] &= ~bit;
    dm_pad_players(pad_slot_mask(&g_slots) | 1); pad_publish(p); pthread_mutex_unlock(&g_slot_mu); return 1;
}
static int axes_data(int32_t src, int32_t device, const float axes[8]) {
    // Idle reports still release game inputs, but only a mapped axis outside its dead zone takes over from touch, or takes a player.
    int live = axis(axes[0]) || axis(axes[1]) || axis(axes[2]) || axis(axes[3]) || pad_axis_buttons(axes);
    pthread_mutex_lock(&g_slot_mu); int p = pad_player(device, src, live); pthread_mutex_unlock(&g_slot_mu);
    if (live) pad_mark_used(device, p);
    if (atomic_load(&g_menu)) {   // the hat moves the selection
        static float hx, hy; float x = axes[6], y = axes[7];
        if (y < -0.5f && hy >= -0.5f) menu_key(DM_BTN_UP); else if (y > 0.5f && hy <= 0.5f) menu_key(DM_BTN_DOWN);
        if (x < -0.5f && hx >= -0.5f) menu_key(DM_BTN_LEFT); else if (x > 0.5f && hx <= 0.5f) menu_key(DM_BTN_RIGHT);
        hx = x; hy = y; return 1;
    }
    if (p < 0) return 1;   // a controller with no player: its idle reports have nothing to release (given to player 1, they let go of player 1's stick)
    pthread_mutex_lock(&g_slot_mu); memcpy(g_ax[p], axes, sizeof g_ax[p]);
    dm_pad_players(pad_slot_mask(&g_slots) | 1); pad_publish(p); pthread_mutex_unlock(&g_slot_mu); return 1;
}
static int tx_axes(const float axis[8]) {
    // the d-pad (reported as a hat on Retroid and many Android handhelds) or the left stick moves the text-entry highlight on edge transitions, as the pause menu uses the hat; touch taps the keys (tx_touch)
    static float thx, thy;
    float hx = axis[6], hy = axis[7], sx = axis[0], sy = axis[1];
    float x = fabsf(sx) > fabsf(hx) ? sx : hx, y = fabsf(sy) > fabsf(hy) ? sy : hy;
    int dx = 0, dy = 0;
    if (y < -0.5f && thy >= -0.5f) dy = -1; else if (y > 0.5f && thy <= 0.5f) dy = 1;
    if (x < -0.5f && thx >= -0.5f) dx = -1; else if (x > 0.5f && thx <= 0.5f) dx = 1;
    thx = x; thy = y;
    if (dx || dy) { pthread_mutex_lock(&g_tx_mu); g_tx.sel = ov_kb_move(g_tx.sel, dx, dy); pthread_mutex_unlock(&g_tx_mu); tx_changed(); }
    return 1;
}
int dm_front_key(int32_t source, int32_t device, int32_t code, int32_t action, int32_t repeat, int32_t meta) {
    if (atomic_load(&g_tx_on)) return tx_key(source, device, code, action, meta);   // the text entry takes every key while it is open
    return key_data(source, device, code, action, repeat);
}
int dm_front_axes(int32_t source, int32_t device, const float axis[8]) {
    if (atomic_load(&g_tx_on)) return tx_axes(axis);
    return axes_data(source, device, axis);
}
// (c3tocco1) Android keeps a finger's moves and gives them once a refresh, worked out for 5 ms before it: a frame of the game got one, two or three of them, so the view turned by uneven steps and up to a
// refresh late (simulated: each picture's turn 28% off an even one, 6-8% with this and the even frames of c3passo1). A shooter asks for each move as the panel gives it (View.requestUnbufferedDispatch, Android 11).
// Asked again at every first finger: another view that asks for its own takes it away. On the thread of the touches, the activity's. DM_C3_UNBUF=0: as before
static void touch_straight(void) {
    static int on = -1, said; static jmethodID mWin, mDec, mReq; JNIEnv *E;
    if (on < 0) { const char *e = getenv("DM_C3_UNBUF"); on = dm_is_c3() && !(e && !atoi(e)); }
    if (!on || !g_host.vm || !g_host.activity || (*g_host.vm)->GetEnv(g_host.vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) return;
    if (!mReq) {
        jclass cA = (*E)->GetObjectClass(E, g_host.activity), cW = (*E)->FindClass(E, "android/view/Window"); if (jx(E)) cW = NULL;
        jclass cV = cW ? (*E)->FindClass(E, "android/view/View") : NULL; if (jx(E)) cV = NULL;
        mWin = cA && cV ? (*E)->GetMethodID(E, cA, "getWindow", "()Landroid/view/Window;") : NULL; if (jx(E)) mWin = NULL;
        mDec = mWin ? (*E)->GetMethodID(E, cW, "getDecorView", "()Landroid/view/View;") : NULL; if (jx(E)) mDec = NULL;
        mReq = mDec ? (*E)->GetMethodID(E, cV, "requestUnbufferedDispatch", "(I)V") : NULL; if (jx(E)) mReq = NULL;
        if (cA) (*E)->DeleteLocalRef(E, cA); if (cW) (*E)->DeleteLocalRef(E, cW); if (cV) (*E)->DeleteLocalRef(E, cV);
        if (!mReq) { on = 0; LOG("[c3tocco] this Android gives the finger's moves once a refresh (before 11)"); return; }
    }
    jobject w = (*E)->CallObjectMethod(E, g_host.activity, mWin); if (jx(E)) w = NULL;
    jobject d = w ? (*E)->CallObjectMethod(E, w, mDec) : NULL; if (jx(E)) d = NULL;
    if (d) { (*E)->CallVoidMethod(E, d, mReq, (jint)2 /* InputDevice.SOURCE_CLASS_POINTER */); if (jx(E)) on = 0; else if (!said) { said = 1; LOG("[c3tocco] the finger's moves come straight from the panel"); } }
    if (d) (*E)->DeleteLocalRef(E, d); if (w) (*E)->DeleteLocalRef(E, w);
}
int dm_front_pointers(int32_t source, int32_t device, int32_t action, int32_t action_pointer, const dm_front_pointer *pointers, int n) {
    if ((source & AINPUT_SOURCE_TOUCHSCREEN) != AINPUT_SOURCE_TOUCHSCREEN) return 0;
    if (action == AMOTION_EVENT_ACTION_DOWN) touch_straight();
    struct dm_front_input in = {.source = source, .device = device, .action = action, .action_pointer = action_pointer,
                                .pointers = n < 16 ? n : 16};
    for (int i = 0; i < in.pointers; i++) in.p[i] = pointers[i];
    touch_event(&in); return 1;
}
// ---- NativeActivity 的壳：框架的回调与队列，转成裸数据交给上面的核心 ----
static int handle_event(AInputEvent *e) {
    int32_t src = AInputEvent_getSource(e);
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY)
        return dm_front_key(src, AInputEvent_getDeviceId(e), AKeyEvent_getKeyCode(e),
                            AKeyEvent_getAction(e), AKeyEvent_getRepeatCount(e), AKeyEvent_getMetaState(e));
    if (src & (AINPUT_SOURCE_JOYSTICK | AINPUT_SOURCE_GAMEPAD)) {
        float axis[8] = {
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Z, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RZ, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0),
        };
        if (axis[4] == 0) axis[4] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0);
        if (axis[5] == 0) axis[5] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0);
        return dm_front_axes(src, AInputEvent_getDeviceId(e), axis);
    }
    if ((src & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) {
        dm_front_pointer p[16];
        int n = (int)AMotionEvent_getPointerCount(e); if (n > 16) n = 16;
        for (int i = 0; i < n; i++) { p[i].id = (int32_t)AMotionEvent_getPointerId(e, (size_t)i) & 31; p[i].x = AMotionEvent_getX(e, (size_t)i); p[i].y = AMotionEvent_getY(e, (size_t)i); }
        return dm_front_pointers(src, AInputEvent_getDeviceId(e),
                                 AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK,
                                 (int32_t)(AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT), p, n);
    }
    return 0;
}
static int on_input(int fd, int events, void *data) {
    (void)fd; (void)events; (void)data;
    AInputEvent *e;
    while (g_queue && AInputQueue_getEvent(g_queue, &e) >= 0) {
        // no preDispatch: the app shows no soft keyboard (the text entry draws its own), and the IME's pre-dispatch swallowed a keyboard's letter keys
        AInputQueue_finishEvent(g_queue, e, handle_event(e));
    }
    return 1;
}
static void ext_touch_drain(void) {
    pthread_mutex_lock(&g_ext_touch_mu);
    ext_touch *item = g_ext_touch_head; g_ext_touch_head = g_ext_touch_tail = NULL;
    pthread_mutex_unlock(&g_ext_touch_mu);
    while (item) { ext_touch *next = item->next; if (dm_external_active() && item->epoch == atomic_load(&g_external_epoch)) handle_event((AInputEvent *)item->event); g_input_release(item->event); free(item); item = next; }
}
// ---- shaking the device: the controller is shaken (DM_BTN_SHAKE: its six-axis sensor, hle_hid.c; Super Mario Odyssey's cap throw) ----
// The accelerometer at 60 Hz on the input thread's looper (no permission needed): gravity is followed by a slow low-pass (about 0.8 s), and a sample whose acceleration beyond it
// exceeds DM_SHAKE_G (1.5 G by default; env.txt overrides) is a hit. The controller is shaken until 120 ms after the last hit: a flick is one shake (the host finishes it as a whole
// cycle) and shaking on keeps it going. It goes through player 1's controller path, so it adds to the on-screen gamepad and a controller alike. Off while the app is in the background
// ---- the device's motion: player 1's six-axis sensor turns as the device does (dm_motion_set, hle_hid.c), as the Joy-Cons turn with the console in handheld mode (aiming
// by motion: The Legend of Zelda: Tears of the Kingdom's bow). The gyroscope at 200 Hz (the Switch sensor's rate) with the latest accelerometer sample, in the screen's frame
// (x right, y to the top edge, z out of the screen: Android gives them in the device's natural orientation, so they turn with the display's rotation, read through JNI every
// 250 ms because a 180-degree flip in sensorLandscape sends no configuration change), angular velocity in revolutions / s and gravity's direction in G (the opposite sign of
// Android's). The same mapping as yuzu's Android front end (EmulationActivity: rotation 270 = (y, -x, z), 90 = (-y, x, z); yuzu divides by 6 for 2 pi). DM_MOTION=0 turns it off
// (the sensor at rest, as before); DM_MOTION_LOG=1 logs the mapped values once a second. Off in the background with the accelerometer
static ASensorEventQueue *g_sq; static const ASensor *g_accel, *g_gyro;
static void shake_sensor(int on) {
    if (!g_sq || !g_accel) return;
    // the rate goes with the registration: enableSensor + setEventRate left it at the default 200 ms on the Y700 (dumpsys sensorservice), too slow for a flick.
    // 200 Hz with the gyroscope (its samples carry the latest acceleration), 60 Hz for shaking alone
    int gyro = on && g_gyro && atomic_load(&g_motion_on);   // the accelerometer's rate follows the gyroscope's registration (its samples carry the latest acceleration)
    if (on) ASensorEventQueue_registerSensor(g_sq, g_accel, gyro ? 5000 : 16667, 0); else ASensorEventQueue_disableSensor(g_sq, g_accel);
    if (g_gyro) { if (gyro) ASensorEventQueue_registerSensor(g_sq, g_gyro, 5000, 0); else ASensorEventQueue_disableSensor(g_sq, g_gyro); }
}
static JNIEnv *g_ienv; static jobject g_display; static jmethodID g_mRotation, g_mRefreshRate;   // the input thread's JNI: Display rotation and refresh
static _Atomic uint64_t g_display_refresh_ns;
static _Atomic int g_refresh_requested;
uint64_t dm_display_refresh_ns(void) {
    // Serialized by the presenter. Only active frame generation without a driver clock asks.
    static int64_t next;
    int64_t now = mono_ns();
    ALooper *looper = atomic_load(&g_ilooper);
    if (looper && now >= next) {
        next = now + 250000000;
        if (!atomic_exchange(&g_refresh_requested, 1)) ALooper_wake(looper);
    }
    return atomic_load(&g_display_refresh_ns);
}
static int g_rot;   // the display's rotation, Surface.ROTATION_0..270 = 0..3
static void rotation_start(void) {
    JavaVM *vm = g_host.vm; JNIEnv *E;
    if (!vm || (*vm)->AttachCurrentThread(vm, &E, NULL) != JNI_OK) { LOG("[RED] front end: the input thread cannot attach to the Java VM: motion keeps rotation 0"); return; }
    jclass cA = (*E)->GetObjectClass(E, g_host.activity); jmethodID mWm = (*E)->GetMethodID(E, cA, "getWindowManager", "()Landroid/view/WindowManager;");
    jobject wm = mWm ? (*E)->CallObjectMethod(E, g_host.activity, mWm) : NULL; if (jx(E) || !wm) { LOG("[RED] front end: no WindowManager: motion keeps rotation 0"); return; }
    jclass cWm = (*E)->FindClass(E, "android/view/WindowManager"), cD = (*E)->FindClass(E, "android/view/Display");
    jmethodID mDisp = cWm ? (*E)->GetMethodID(E, cWm, "getDefaultDisplay", "()Landroid/view/Display;") : NULL; if (jx(E) || !mDisp || !cD) return;
    jobject d = (*E)->CallObjectMethod(E, wm, mDisp); g_mRotation = (*E)->GetMethodID(E, cD, "getRotation", "()I"); if (jx(E) || !d || !g_mRotation) return;
    g_display = (*E)->NewGlobalRef(E, d); g_ienv = E;
    g_mRefreshRate = (*E)->GetMethodID(E, cD, "getRefreshRate", "()F"); jx(E);
}
static void display_refresh_sample(void) {
    uint64_t period = 0;
    if (g_display && g_mRefreshRate) {
        float hz = (*g_ienv)->CallFloatMethod(g_ienv, g_display, g_mRefreshRate);
        if (!jx(g_ienv) && hz >= 20 && hz <= 1000) period = (uint64_t)(1e9 / hz);
    }
    atomic_store(&g_display_refresh_ns, period);
}
static void rotation_poll(int64_t now) {
    static int64_t next; static int first = 1;
    if (!g_display || now < next) return;
    next = now + 250000000;
    int r = (*g_ienv)->CallIntMethod(g_ienv, g_display, g_mRotation); if (jx(g_ienv)) return;
    if ((r & 3) != g_rot || first) LOG("front end: display rotation %d degrees: motion axes follow it", (r & 3) * 90);
    g_rot = r & 3; first = 0;
}
static int gyro_local(void) { static int lg = -1; if (lg < 0) { const char *v = getenv("DM_C3_GYRO_LOCAL"); lg = !(v && atoi(v) == 0);   /* on unless DM_C3_GYRO_LOCAL=0 */ if (lg) LOG("[c3gyro] the gyroscope in the phone's own frame (DM_C3_GYRO_LOCAL=1)"); } return lg; }   // (c3gyroloc1)
static void motion_feed(const ASensorEvent *e, const double acc[3]) {   // a gyroscope sample with the latest acceleration (device frame, m/s^2) → the host
    static int log = -1; static int64_t logged;
    if (!atomic_load(&g_motion_on)) return;   // the menu's row was switched off: in-flight samples after the unregister go nowhere
    if (log < 0) { const char *v = getenv("DM_MOTION_LOG"); log = v && atoi(v) > 0; }
    rotation_poll(e->timestamp);
    double g[3] = {e->vector.x, e->vector.y, e->vector.z}, a[3] = {acc[0], acc[1], acc[2]};
    // device (natural orientation) → screen: 90 = (-y, x), 180 = (-x, -y), 270 = (y, -x); z stays
    for (double *v = g; v; v = v == g ? a : NULL) { double x = v[0], y = v[1];
        switch (g_rot) { case 1: v[0] = -y; v[1] = x; break; case 2: v[0] = -x; v[1] = -y; break; case 3: v[0] = y; v[1] = -x; break; default: break; } }
    float fa[3], fg[3];
    double gk = 1; int aim = 0;
    if (dm_is_c3()) {   // aiming as the finger's look has it: not a vehicle's brake or the C4's key, the same ZL
        aim = ((atomic_load(&g_touch_btn) & DM_BTN_ZL) || atomic_load(&g_pad_aim)) && dm_c3_ctx_mask() == ~0u && !dm_c3_car_pad() && !c3_det();
        gk = c3_sens_k(dm_c3_sens(aim ? 3 : 2)); }   // the menu's Gyro sensitivity and Gyro aim sensitivity (the finger's turn is added after it, with its own)
    for (int i = 0; i < 3; i++) { fg[i] = (float)(g[i] * gk / (2 * M_PI)); fa[i] = (float)(-a[i] / ASENSOR_STANDARD_GRAVITY); }
    if (dm_is_c3()) {   // the game standing still (a menu, a load): the phone is told as held still, so the view is where it was when the game goes on
        int dm_c3_view_still(void); static float held[3]; static int was;
        if (dm_c3_view_still()) { if (!was) { was = 1; memcpy(held, fa, sizeof held); } memcpy(fa, held, sizeof fa); fg[0] = fg[1] = fg[2] = 0; } else was = 0;
    }
    {   // (patch-c3yaw1) DM_C3_YAWFIX (default 1, 0 = off): the real gyroscope's turn about gravity (the view's yaw) is put whole on the screen's vertical axis (y), so a tilted phone
        // does not split it between y and z (a game that reads one axis lost cos(tilt) of it). fa = the acceleration in G (screen frame), its direction is gravity's.
        static int yf = -1; if (yf < 0) { const char *v = getenv("DM_C3_YAWFIX"); yf = v ? atoi(v) != 0 : 1; }
        double n = sqrt((double)fa[0] * fa[0] + (double)fa[1] * fa[1] + (double)fa[2] * fa[2]);
        if (yf && !gyro_local() && n > 0.6 && n < 1.6 && fabs(fa[1] / n) > 0.3) {   // phone not flat: gravity has a real y share
            double u0 = fa[0] / n, u1 = fa[1] / n, u2 = fa[2] / n, yaw = fg[0] * u0 + fg[1] * u1 + fg[2] * u2;
            double sy = u1 < 0 ? -1.0 : 1.0;
            fg[0] -= (float)(yaw * u0); fg[1] -= (float)(yaw * u1); fg[2] -= (float)(yaw * u2);   // what is left: the turns about the other axes
            fg[1] += (float)(yaw * sy);
        }
    }
    {   // (c3gyroloc1) DM_C3_GYRO_LOCAL=1: the gyroscope in the phone's own frame. The game is told the phone is always held upright (gravity toward the bottom edge),
        // so a turn about the phone's short side is always the view's left / right, lying down too (with the real gravity a phone held over the face turned about an axis
        // far from gravity's, and the view moved little). The up / down turns the reference with them (tl_step on the finger's rotation, shared), so it never fights them
        if (gyro_local()) {
            static int64_t lp; double dt = lp && e->timestamp > lp ? (double)(e->timestamp - lp) / 1e9 : 0; if (dt > 0.05) dt = 0.05; lp = e->timestamp;
            // (Direct look for the phone's turn too) The game's own way drops slow turns whole, and slows a scope of 8 x as little as plain sights (x 0.75): at a low sensitivity the aim stood still and then
            // jumped. On foot the phone's turn goes to the view as the finger's does (c3_cam.c: slower with a scope's zoom); in a vehicle, in a menu or while the view is not the player's the game gets it as before.
            // Very slow turns (under 0.6 degrees a second: the sensor's own drift, the phone lying still) fade out. DM_C3_DGYRO=0: always the game's way
            { static int dg = -1; if (dg < 0) { const char *v = getenv("DM_C3_DGYRO"); dg = !(v && !atoi(v)); LOG("[c3gyro] the phone's turn %s", dg ? "goes to the view directly on foot" : "goes through the game (DM_C3_DGYRO=0)"); }
              if (dg && dt > 0) {
                  int dm_c3_dlook_add(double, double, int); double raw = hypot(fg[0], fg[1]) / (gk > 0 ? gk : 1) * 360, k = (aim ? 0.75 : 1) * fmin(1, raw / 0.6) * dt;
                  if (dm_c3_dlook_add(fg[0] * k, fg[1] * k, c3_dlook())) fg[0] = fg[1] = 0; } }
            if (dt > 0) tl_step(fg[0], 0, dt);   // the real up / down turn turns the reference
            { static double ret = -1; if (ret < 0) { const char *v = getenv("DM_C3_GYRO_RET"); ret = v && atof(v) >= 0 ? atof(v) : 0.0; }   // (c3gyroloc2) how fast the reference drifts back to upright, per second: 0 = never (the default); 0.5 pulled the view back to the centre when sitting with the phone tilted
              double *q = g_tl_q, k = dt * ret; q[0] += (1 - q[0]) * k; q[1] -= q[1] * k; q[2] -= q[2] * k; q[3] -= q[3] * k;   // back to upright over a few seconds (no long drift)
              double m = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); if (m > 1e-9) for (int i = 0; i < 4; i++) q[i] /= m; }
            const float up[3] = {0, -1, 0}; float r[3]; tl_acc(up, r); fa[0] = r[0]; fa[1] = r[1]; fa[2] = r[2];
            fg[2] = 0;   // the roll is not the view's
            // (c3gyroloc3) the left / right turn is about gravity, as the finger's: put on the phone's own y it agreed with the reference only with the view level. Looking up or
            // down it also tilted the view and moved it up / down, and the host's fusion pulled that back over 2 to 3 seconds: the aim crept after every turn
            { float t[3]; tl_gyro(fa, fg[0], fg[1], t); fg[0] = t[0]; fg[1] = t[1]; fg[2] = t[2]; }
            if (g_tl_on > 0) {   // the finger's turn on top, as before
                static int64_t pv; double dt2 = pv && e->timestamp > pv ? (double)(e->timestamp - pv) / 1e9 : 0; if (dt2 > 0.05) dt2 = 0.05; pv = e->timestamp;
                double wx, wy; tl_take(dt2, &wx, &wy);
                if (wx != 0 || wy != 0) { tl_step(wx, 0, dt2); tl_acc(up, r); fa[0] = r[0]; fa[1] = r[1]; fa[2] = r[2]; float t[3]; tl_gyro(fa, wx, wy, t); fg[0] += t[0]; fg[1] += t[1]; fg[2] += t[2]; }
            }
            goto c3_fed;
        }
    }
    if (g_tl_on > 0) {
        // (patch-c3look1) the step is the sensor's own (its timestamps, as mo_set integrates them), so the share taken turns exactly that much
        static int64_t prev; double dt = prev && e->timestamp > prev ? (double)(e->timestamp - prev) / 1e9 : 0; if (dt > 0.05) dt = 0.05; prev = e->timestamp;
        double wx, wy; tl_take(dt, &wx, &wy); int moving = wx != 0 || wy != 0;
        float rot[3];
        if (moving) tl_step(wx, 0, dt);   // only the pitch turns the acceleration; the yaw is about gravity's own axis
        tl_acc(fa, rot); fa[0] = rot[0]; fa[1] = rot[1]; fa[2] = rot[2];
        if (moving) { float t[3]; tl_gyro(fa, wx, wy, t); fg[0] += t[0]; fg[1] += t[1]; fg[2] += t[2]; }
    }   // the finger's turn (DM_TLOOK), as if the device turned
c3_fed:
    dm_motion_set(fa, fg, e->timestamp);
    if (log && e->timestamp - logged >= 1000000000) { logged = e->timestamp;
        LOG("front end: motion (rotation %d) acc %+.2f %+.2f %+.2f G, gyro %+.3f %+.3f %+.3f rev/s", g_rot * 90, fa[0], fa[1], fa[2], fg[0], fg[1], fg[2]); }
}
// Opt in only after checking the game's raw-motion gestures on the target device.
// The default keeps the verified automatic Shake path, including on gyro devices.
static int motion_raw(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_MOTION_RAW"); on = e && atoi(e) > 0; }
    return on;
}
static int on_sensor(int fd, int events, void *data) {
    (void)fd; (void)events; (void)data;
    static double thr, gx, gy, gz, peak, acc[3] = {0, 0, ASENSOR_STANDARD_GRAVITY}; static int64_t last = -1, prev_t; static int init;
    if (!thr) { const char *e = getenv("DM_SHAKE_G"); thr = e && atof(e) > 0 ? atof(e) : 1.5; }
    ASensorEvent ev[16]; ssize_t n;
    while ((n = ASensorEventQueue_getEvents(g_sq, ev, 16)) > 0) for (ssize_t i = 0; i < n; i++) {
        if (ev[i].type == ASENSOR_TYPE_GYROSCOPE) { motion_feed(&ev[i], acc); continue; }
        if (ev[i].type != ASENSOR_TYPE_ACCELEROMETER) continue;
        acc[0] = ev[i].acceleration.x; acc[1] = ev[i].acceleration.y; acc[2] = ev[i].acceleration.z;
        // Opt-in raw motion keeps a flick's measured direction instead of the fixed
        // DM_BTN_SHAKE waveform. Without a gyroscope the shake fallback stays active.
        if (g_gyro && motion_raw()) continue;
        double x = ev[i].acceleration.x / ASENSOR_STANDARD_GRAVITY, y = ev[i].acceleration.y / ASENSOR_STANDARD_GRAVITY, z = ev[i].acceleration.z / ASENSOR_STANDARD_GRAVITY;
        if (!init) { gx = x; gy = y; gz = z; init = 1; prev_t = ev[i].timestamp; }
        double dx = x - gx, dy = y - gy, dz = z - gz, g = sqrt(dx * dx + dy * dy + dz * dz);
        // gravity's low-pass: 0.02 a sample at 60 Hz, about 0.8 s, whatever the rate (200 Hz with the gyroscope)
        double dt = (double)(ev[i].timestamp - prev_t) / 1e9, k = 1 - exp(-(dt > 0 && dt < 0.5 ? dt : 1 / 60.0) / 0.825); prev_t = ev[i].timestamp;
        gx += (x - gx) * k; gy += (y - gy) * k; gz += (z - gz) * k;
        if (g > thr) { if (last < 0) peak = 0; last = ev[i].timestamp; peak = fmax(peak, g); }
        int on = last >= 0 && ev[i].timestamp - last < 120000000;
        if (!on && last >= 0) { LOG("front end: device shaken (peak %.1f G)", peak); last = -1; }
        uint64_t want = on ? DM_BTN_SHAKE : 0;
        if (want != g_shake_btn) { g_shake_btn = want; pthread_mutex_lock(&g_slot_mu); pad_publish(0); pthread_mutex_unlock(&g_slot_mu); }
    }
    return 1;
}
static void shake_start(void) {
    ASensorManager *m = ASensorManager_getInstanceForPackage(NULL);
    g_accel = m ? ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_ACCELEROMETER) : NULL;
    if (!g_accel) { LOG("front end: no accelerometer, shaking the device does nothing"); return; }
    g_sq = ASensorManager_createEventQueue(m, g_ilooper, 2, on_sensor, NULL);
    const char *e = getenv("DM_SHAKE_G"), *mo = getenv("DM_MOTION");
    atomic_store(&g_motion_on, !(mo && !atoi(mo)));   // DM_MOTION=0 (env.txt, the app's per-game setting, settings.txt's motion=) starts it off; the menu's row flips it live
    if (atomic_load(&g_motion_on)) {
        g_gyro = ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_GYROSCOPE);
        if (g_gyro) LOG("front end: the device's gyroscope (%s) moves the controller's six-axis sensor", ASensor_getName(g_gyro));
        else LOG("front end: no gyroscope: using accelerometer-only shake");
    } else LOG("front end: DM_MOTION=0: using accelerometer-only shake");
    if (g_gyro && motion_raw()) LOG("front end: DM_MOTION_RAW=1: raw device motion without automatic shake override");
    else LOG("front end: shaking the device shakes the controller (threshold %.2f G)", e && atof(e) > 0 ? atof(e) : 1.5);
    shake_sensor(!atomic_load(&g_bg));
}
// The pause menu's Motion aiming row (OVM_MOTION): live, and settings.txt's motion= shadows env.txt's DM_MOTION
// from the first press (as fps_target does). The gyroscope's registration follows at once — shake_sensor re-rates
// the accelerometer with it (200 Hz with the gyroscope, 60 Hz alone) — and a still sample settles the sensor, so
// the game reads a resting controller rather than a turn frozen mid-aim.
static void motion_set(int on) {
    atomic_store(&g_motion_on, on);
    setenv("DM_MOTION", on ? "1" : "0", 1);
    if (on && !g_gyro) {   // booted with DM_MOTION=0: the lookup happens on the first switch-on
        ASensorManager *m = ASensorManager_getInstanceForPackage(NULL);
        g_gyro = m ? ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_GYROSCOPE) : NULL;
        if (g_gyro) LOG("front end: the device's gyroscope (%s) moves the controller's six-axis sensor", ASensor_getName(g_gyro));
        else LOG("front end: no gyroscope: using accelerometer-only shake");
    }
    shake_sensor(!atomic_load(&g_bg));
    if (!on) { const float rest[3] = {0, 0, -1}, still[3] = {0, 0, 0}; dm_motion_set(rest, still, mono_ns()); }
    atomic_fetch_add(&g_fps_ver, 1);   // (no bit of dm_menu_state is free: the change count draws the panel again, as the GPU turbo's row does)
}
static void *input_thread(void *a) {
    (void)a; JNIEnv *E;
    if (g_vm && (*g_vm)->AttachCurrentThread(g_vm, &E, NULL) == JNI_OK) {   // for pad_key_now and pad_dev_kind; InputDevice.getDevice and getName are needed, getDescriptor is optional
        jclass c = (*E)->FindClass(E, "android/view/InputDevice");
        if (!jx(E) && c) {
            g_in_get = (*E)->GetStaticMethodID(E, c, "getDevice", "(I)Landroid/view/InputDevice;"); jx(E);
            g_in_desc = (*E)->GetMethodID(E, c, "getDescriptor", "()Ljava/lang/String;"); jx(E);
            g_in_name = (*E)->GetMethodID(E, c, "getName", "()Ljava/lang/String;"); jx(E);
            g_in_src = (*E)->GetMethodID(E, c, "getSources", "()I"); jx(E);   // pad_dev_kind: without these the event's source decides
            g_in_virt = (*E)->GetMethodID(E, c, "isVirtual", "()Z"); jx(E);
            if (g_in_get && g_in_name) g_in_cls = (*E)->NewGlobalRef(E, c);
            (*E)->DeleteLocalRef(E, c);
        }
    }
    g_ilooper = ALooper_prepare(0);
    rotation_start();   // frame generation also needs the display's refresh rate when motion sensors are disabled or absent
    shake_start();
    uint64_t prev = 0, latched = 0, sample = 0; int64_t since = 0;
    for (;;) {
        ALooper_pollOnce(latched ? 10 : -1, NULL, NULL, NULL);
        if (atomic_exchange(&g_refresh_requested, 0)) display_refresh_sample();
        ext_touch_drain();
        if (!dm_external_active()) { prev = latched = 0; atomic_store(&g_ext_presses, 0); atomic_store(&g_ext_touch_enabled, 0); continue; }
        if (atomic_load(&g_ext_touch_enabled)) continue;
        int toggle = atomic_exchange(&g_ext_menu, 0);
        if (toggle & 1) { if (atomic_load(&g_menu)) menu_close(); else menu_open(0); }
        uint64_t b = atomic_load(&g_ext_buttons), presses = atomic_exchange(&g_ext_presses, 0);
        if (atomic_load(&g_menu)) { uint64_t down = (b & ~prev) | presses; latched = 0; for (int i = 0; i < 16; i++) if (down & (1ull << i)) menu_key(1ull << i); dm_input_set(0, 0, 0, 0, 0); }
        else {
            int64_t elapsed = mono_ns() - since;
            if (latched && ((elapsed >= 20000000 && dm_input_samples() != sample) || elapsed >= 100000000)) latched = 0;
            if (presses) { latched |= presses; sample = dm_input_samples(); since = mono_ns(); }
            dm_input_set(b | latched, atomic_load(&g_ext_lx), atomic_load(&g_ext_ly), atomic_load(&g_ext_rx), atomic_load(&g_ext_ry));
        }
        prev = b;
    }
    return NULL;
}
// Both shells start it (front_input.h): the accelerometer/gyroscope (shake_start), the display's rotation and
// refresh polling (rotation_start) and the external screen's controller live on this thread. The app's JNI
// adapter missed it after the neutral-core switch — the gyroscope was never registered (dumpsys sensorservice:
// no connection from the app's uid) and motion aiming was dead (Tears of the Kingdom's bow, v0.4.1-alpha04).
void dm_front_input_start(void) {
    static int started; if (started++) return;
    pthread_t t; pthread_create(&t, NULL, input_thread, NULL); pthread_detach(t);
}
static void on_queue_created(ANativeActivity *a, AInputQueue *q) { (void)a; g_queue = q; while (!g_ilooper) usleep(1000); AInputQueue_attachLooper(q, g_ilooper, 1, on_input, NULL); }
static void on_queue_destroyed(ANativeActivity *a, AInputQueue *q) { (void)a; AInputQueue_detachLooper(q); g_queue = NULL; }

// ---- the host ----
int main(int argc, char **argv);   // dm/host/main.c
static void *host_thread(void *a) {
    (void)a;
    char mods[600]; snprintf(mods, sizeof mods, "%s/mods", g_root);
    char *argv[] = {"dmhost", mods, NULL};
    atomic_store(&g_running, 1);
    int rc = main(2, argv);
    LOG("host returned %d", rc);
    { void hlecount_flush(void); hlecount_flush(); }   // DM_HLECOUNT: nnMain's normal return also leaves by _exit, which does not run atexit
    dm_perf_gpu_release();   // the game ended itself: the device-wide KGSL property outlives the process (perf_android.c)
    _exit(rc);
}
static void env_file(const char *path) {   // KEY=VALUE per line (# comments): switches without rebuilding, as the iOS app's Documents/env.txt
    FILE *f = fopen(path, "r"); char line[1024], rows[4096] = ""; size_t n = 0; int nrows = 0;
    if (!f) { LOG("env.txt: none"); return; }
    while (fgets(line, sizeof line, f)) {
        char *e = line + strlen(line); while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '='); if (!eq) continue;
        if (n < sizeof rows) n += (size_t)snprintf(rows + n, sizeof rows - n, "%s%s", nrows ? " " : "", line);   // (before the row is split for setenv)
        nrows++; *eq = 0; setenv(line, eq + 1, 1);
    }
    fclose(f);
    // the port's switches (porter's options: DM_VK_MT_REPLAY, DM_VK_DRIVER, DM_MENU_BUTTON..., the profile's env rows, a player's own edits), so a report's log shows them
    LOG("env.txt: %d rows: %s%s", nrows, rows, n >= sizeof rows ? " ..." : "");
}

static const char *prop(const char *name, char *v) { if (__system_property_get(name, v) <= 0) snprintf(v, PROP_VALUE_MAX, "?"); return v; }
// the first line of log.txt: which nx2android built the app (build.py's dm_build_info.h) and the device it runs on, so an issue's log alone names the version
// and the phone (issue #664's log had neither)
static void log_build_line(int sdk) {
    char mf[PROP_VALUE_MAX], md[PROP_VALUE_MAX], dv[PROP_VALUE_MAX], soc[PROP_VALUE_MAX], plat[PROP_VALUE_MAX], rel[PROP_VALUE_MAX], rom[PROP_VALUE_MAX];
    struct utsname u; if (uname(&u)) snprintf(u.release, sizeof u.release, "?");
    long pages = sysconf(_SC_PHYS_PAGES), psz = sysconf(_SC_PAGESIZE);
#ifdef DM_RELEASE
    const char *kind = "release";
#else
    const char *kind = "debug";
#endif
    LOG("nx2android %s (%s, from %s), %s host, game %s | device %s %s (%s), SoC %s (%s), Android %s (API %d), build %s, kernel %s, memory %.1f GB",
        DM_BUILD_VERSION, DM_BUILD_DESCRIBE, DM_BUILD_FROM, kind, DM_GAME_ID,
        prop("ro.product.manufacturer", mf), prop("ro.product.model", md), prop("ro.product.device", dv), prop("ro.soc.model", soc), prop("ro.board.platform", plat),
        prop("ro.build.version.release", rel), sdk, prop("ro.build.display.id", rom), u.release, pages > 0 && psz > 0 ? (double)pages * psz / (1 << 30) : 0.0);
}

static void select_game_language(JNIEnv *env) {
    const char *setting = getenv("DM_LANG");
    if (!setting || strcmp(setting, "system")) return;
    const char *supported = getenv("DM_LANG_SUPPORTED");
    const char *code = android_game_language("", supported);
    if ((*env)->PushLocalFrame(env, 4) == JNI_OK) {
        do {
            jclass locale = (*env)->FindClass(env, "java/util/Locale");
            if (jx(env) || !locale) break;
            jmethodID get = (*env)->GetStaticMethodID(env, locale, "getDefault", "()Ljava/util/Locale;");
            if (jx(env) || !get) break;
            jmethodID tag = (*env)->GetMethodID(env, locale, "toLanguageTag", "()Ljava/lang/String;");
            if (jx(env) || !tag) break;
            jobject current = (*env)->CallStaticObjectMethod(env, locale, get);
            if (jx(env) || !current) break;
            jstring value = (*env)->CallObjectMethod(env, current, tag);
            if (jx(env) || !value) break;
            const char *locale_tag = (*env)->GetStringUTFChars(env, value, NULL);
            if (jx(env) || !locale_tag) break;
            code = android_game_language(locale_tag, supported);
            LOG("[locale] Android %s -> game %s", locale_tag, code);
            (*env)->ReleaseStringUTFChars(env, value, locale_tag);
        } while (0);
        (*env)->PopLocalFrame(env, NULL);
    } else jx(env);
    setenv("DM_LANG", code, 1);
}

// ---- a RomFS outside the app's files folder (env.txt's DM_ROMFS, written by porter install --romfs-at: a game dump another app also reads, a folder on the SD card). The app
// reads it only with All files access (the appop MANAGE_EXTERNAL_STORAGE, Android 11 on) or, on Android 10, READ_EXTERNAL_STORAGE in the legacy storage view: mkapk.py asks
// for both and porter grants them over adb. Without it scoped storage gives the app none of the files another app made there, and the game would fail somewhere in its
// boot with nothing that says why: the app says so in the log, opens Android's page for the switch and ends (not yet seen on a device: the check is from Android's rules) ----
static void open_access_page(JNIEnv *E, jobject a, int sdk) {   // the app's All files access switch (Android 10: its app info page, where its permissions are)
    char uri[300];
    do {
        jclass cA = (*E)->GetObjectClass(E, a); jmethodID mPkg = (*E)->GetMethodID(E, cA, "getPackageName", "()Ljava/lang/String;");
        jstring pkg = mPkg ? (*E)->CallObjectMethod(E, a, mPkg) : NULL; if (jx(E) || !pkg) break;
        const char *pc = (*E)->GetStringUTFChars(E, pkg, NULL); snprintf(uri, sizeof uri, "package:%s", pc ? pc : ""); if (pc) (*E)->ReleaseStringUTFChars(E, pkg, pc);
        jclass cU = (*E)->FindClass(E, "android/net/Uri"); jmethodID mParse = cU ? (*E)->GetStaticMethodID(E, cU, "parse", "(Ljava/lang/String;)Landroid/net/Uri;") : NULL; if (jx(E) || !mParse) break;
        jobject u = (*E)->CallStaticObjectMethod(E, cU, mParse, (*E)->NewStringUTF(E, uri)); if (jx(E) || !u) break;
        jclass cI = (*E)->FindClass(E, "android/content/Intent"); jmethodID mNew = cI ? (*E)->GetMethodID(E, cI, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V") : NULL; if (jx(E) || !mNew) break;
        jmethodID mStart = (*E)->GetMethodID(E, cA, "startActivity", "(Landroid/content/Intent;)V"); if (jx(E) || !mStart) break;
        const char *pages[] = {sdk >= 30 ? "android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION" : "android.settings.APPLICATION_DETAILS_SETTINGS", "android.settings.APPLICATION_DETAILS_SETTINGS"};
        for (int i = 0; i < 2; i++) {   // a device without the first page (ActivityNotFoundException) gets the app's info page
            jobject it = (*E)->NewObject(E, cI, mNew, (*E)->NewStringUTF(E, pages[i]), u);
            if (!jx(E) && it) { (*E)->CallVoidMethod(E, a, mStart, it); if (!jx(E)) { LOG("RomFS: opened Android's page %s for the app", pages[i]); return; } }
        }
    } while (0);
    LOG("[RED] RomFS: Android's All files access page could not be opened: open it by hand (Settings > Apps > the game)");
}
static int romfs_readable(JNIEnv *E, jobject activity, const char *internal, int sdk) {   // 0: the game cannot read its RomFS, and the app ends
    const char *r = getenv("DM_ROMFS"), *own[] = {g_root, internal}; char rr[4096], orr[4096];
    const char *rp = r && realpath(r, rr) ? rr : r;   // canonical paths: /sdcard/… is the /storage/emulated/0/… Android names the files folder by
    for (int i = 0; i < 2; i++) { const char *o = own[i] && realpath(own[i], orr) ? orr : own[i]; size_t n = o ? strlen(o) : 0;
        if (!rp || (n && !strncmp(rp, o, n) && (rp[n] == '/' || !rp[n]))) return 1; }   // the app's own folders need no permission
    jclass c; jmethodID m; int ok = -1;   // -1: not known
    if (sdk >= 30) { c = (*E)->FindClass(E, "android/os/Environment"); m = c ? (*E)->GetStaticMethodID(E, c, "isExternalStorageManager", "()Z") : NULL; if (m) ok = (*E)->CallStaticBooleanMethod(E, c, m) ? 1 : 0; }
    else { jstring s = (*E)->NewStringUTF(E, "android.permission.READ_EXTERNAL_STORAGE"); c = (*E)->GetObjectClass(E, activity);
           m = s ? (*E)->GetMethodID(E, c, "checkSelfPermission", "(Ljava/lang/String;)I") : NULL; if (m) ok = (*E)->CallIntMethod(E, activity, m, s) == 0; }   // PERMISSION_GRANTED
    if (jx(E)) ok = -1;
    const char *what = sdk >= 30 ? "All files access" : "the storage permission (READ_EXTERNAL_STORAGE)";
    if (!ok) {
        LOG("[RED] RomFS: %s is outside the app's files folder, and the app does not have %s, so the game cannot read its files there: the game is not started. "
            "Allow it on the device (%s), or install again with porter install, which grants it over adb; the app opens that page and ends",
            r, what, sdk >= 30 ? "Settings > Apps > the game > All files access" : "Settings > Apps > the game > Permissions > Files and media");
        open_access_page(E, activity, sdk); return 0;
    }
    if (ok < 0) LOG("[RED] RomFS: %s is outside the app's files folder, and whether the app has %s is not known (a Java call failed): starting the game anyway", r, what);
    struct stat st; int e = stat(r, &st) ? errno : S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
    if (e) { LOG("[RED] RomFS: %s is not there (errno=%d): an SD card that is not in, or a folder moved or renamed; porter install --romfs-at <folder> points the app at it "
                 "(--romfs-at app: back into the files folder). The game is not started", r, e); return 0; }
    LOG("RomFS: %s, outside the app's files folder (%s granted)", r, what);
    return 1;
}
// The data root the launching intent names (the extra "nx2a.data_root"): a hosting app that keeps several games in
// one package says here which folder is this game's. Without it the rule below stands (an APK of its own carries
// no intent: its data is in its own external directory). The intent comes off the activity's Java object
// (the ANativeActivity struct does not carry it).
static const char *intent_data_root(JNIEnv *env, ANativeActivity *act) {
    static char root[512];
    if (!env || !act->clazz) return NULL;
    jclass cls = (*env)->GetObjectClass(env, act->clazz);
    if (!cls) return NULL;
    jmethodID gi = (*env)->GetMethodID(env, cls, "getIntent", "()Landroid/content/Intent;");
    if (!gi) (*env)->ExceptionClear(env);
    jobject intent = gi ? (*env)->CallObjectMethod(env, act->clazz, gi) : NULL;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    const char *out = NULL;
    if (intent) {
        jclass icls = (*env)->GetObjectClass(env, intent);
        jmethodID get = icls ? (*env)->GetMethodID(env, icls, "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;") : NULL;
        if (!get) (*env)->ExceptionClear(env);
        jstring key = get ? (jstring)(*env)->NewStringUTF(env, "nx2a.data_root") : NULL;
        jstring value = key ? (jstring)(*env)->CallObjectMethod(env, intent, get, key) : NULL;
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (value) {
            const char *s = (*env)->GetStringUTFChars(env, value, NULL);
            if (s) { snprintf(root, sizeof root, "%s", s); (*env)->ReleaseStringUTFChars(env, value, s); out = root; }
            (*env)->DeleteLocalRef(env, value);
        }
        if (key) (*env)->DeleteLocalRef(env, key);
        if (icls) (*env)->DeleteLocalRef(env, icls);
        (*env)->DeleteLocalRef(env, intent);
    }
    (*env)->DeleteLocalRef(env, cls);
    return out;
}

// ---- 中性引导：壳准备好数据根与环境后调用（NativeActivity 的 onCreate、App 的 JNI 适配层、将来的 Linux 前端）。
// jvm/env/activity 是宿主的 Java 对象（Java 方法回调与监视线程用）。返回 0 = 游戏开跑；非 0 = 壳应当结束自己
// （存档管理要求结束、RomFS 不可读——退出标记已置，壳在 resume 时结束自己）。----
int dm_front_boot(const char *root, const char *internal, int32_t dpi, int32_t sdk,
                  JavaVM *jvm, JNIEnv *env, jobject activity, AAssetManager *assets) {
    snprintf(g_root, sizeof g_root, "%s", root);
    snprintf(g_host.internal, sizeof g_host.internal, "%s", internal);
    // 壳给来的 activity 是本次调用的局部引用（NativeActivity 的 clazz 除外）——监视线程与回调在引导返回之后
    // 还要用它，这里转成全局引用（一个进程一个游戏，引用随之活到进程结束）。
    if (activity) activity = (*env)->NewGlobalRef(env, activity);
    g_host.vm = jvm; g_host.env = env; g_host.activity = activity; g_host.assets = assets;
    g_dpi = dpi;
    jclass activity_class = (*env)->GetObjectClass(env, activity);
    if (activity_class) g_audio_menu_method = (*env)->GetMethodID(env, activity_class, "openAudioMenu", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);   // a shell without the audio menu leaves a pending exception; the next lookup would abort on it
    if (activity_class) g_exit_method = (*env)->GetMethodID(env, activity_class, "exitGame", "()V");   // the pause menu's Exit game (menu_exit); absent in the standalone shell
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) g_lossless_import_method = (*env)->GetMethodID(env, activity_class, "importLosslessDll", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) (*env)->DeleteLocalRef(env, activity_class);
    char p[700];
    snprintf(p, sizeof p, "%s/log.txt", g_root); char prev[720]; snprintf(prev, sizeof prev, "%s/log.prev.txt", g_root); rename(p, prev);
    if (!freopen(p, "w", stderr)) __android_log_print(ANDROID_LOG_ERROR, "dmhost", "cannot write %s", p);
    setvbuf(stderr, NULL, _IOLBF, 0);
    log_build_line(sdk);
    setenv("DM_ROOT", g_root, 1);
    snprintf(p, sizeof p, "%s/RomFS", g_root); setenv("DM_ROMFS", p, 0);
    snprintf(p, sizeof p, "%s/save", internal); mkdir(p, 0700); setenv("DM_SAVE", p, 0);
    snprintf(p, sizeof p, "%s/temp", internal); mkdir(p, 0700); setenv("DM_TEMP", p, 0);
    snprintf(p, sizeof p, "%s/shaders.dmsv", g_root); setenv("DM_VK_SHADERS", p, 0);
    snprintf(p, sizeof p, "%s/env.txt", g_root); env_file(p);
    // 上游一包一游戏，存档平铺在 internal；手机的一个进程装多个游戏，按 DM_GAME_ID（壳从启动参数设置，
    // 旧包的 env.txt 也可能带）分开——旧前端的布局，玩家的既有存档就在这些子目录里
    { const char *gid = getenv("DM_GAME_ID"); char sub[80] = "", q[800];
      if (gid && gid[0] && strlen(gid) < sizeof sub - 2) snprintf(sub, sizeof sub, "/%s", gid);
      if (sub[0]) { snprintf(q, sizeof q, "%s%s", getenv("DM_SAVE"), sub); mkdir(q, 0700); setenv("DM_SAVE", q, 1);
                    snprintf(q, sizeof q, "%s%s", getenv("DM_TEMP"), sub); mkdir(q, 0700); setenv("DM_TEMP", q, 1); } }
    select_game_language(env);   // the game's language from the device's locale (DM_LANG=system follows it)
    { const char *e = getenv("DM_MENU_BUTTON"); if (e && *e && !atoi(e)) { atomic_store(&g_menu_btn, 0); LOG("[overlay] DM_MENU_BUTTON=0: no menu button (Back opens the menu)"); } }
#ifdef DM_RELEASE
    unsetenv("DM_CTL");   // a release build takes no remote key presses (the control file is a development tool)
#endif
    // the save manager's requests (saves_android.c), before the host mounts the save: an import chosen in the menu or pushed by porter, an export porter asks for
    if (dm_saves_start(g_root)) { LOG("[saves] the request asked the app to end: the game is not started"); g_quit = 1; return 1; }
    if (!romfs_readable(env, activity, internal, sdk)) { g_quit = 1; return 1; }   // after the save manager's requests, which need no RomFS
    c3_pad_start(env);   // before anything asks which HUD this run has
    settings_load();
    g_c3_exported = !strstr(internal, "/com.nx.arm.c3");
    c3_shape_screen(env, activity);   // (c3forma1)
    if (dm_is_c3() && getenv("DM_ROMFS")) c3_intro_cfg(getenv("DM_ROMFS"), dm_c3_intro());   // (c3loghi1)
    g_vm = jvm;
    { pthread_t w; if (!pthread_create(&w, NULL, pad_watch, jvm)) pthread_detach(w); }
    { pthread_t w; if (!pthread_create(&w, NULL, temp_watch, jvm)) pthread_detach(w); }
    LOG("NX2A host on Android: files %s, RomFS %s, saves %s", g_root, getenv("DM_ROMFS"), internal);
    // The game's main thread: a 16 MB stack mapped here and handed over whole (pthread_attr_setstack), so the range pthread_getattr_np reports, which
    // svcQueryMemory gives the game as its main thread stack (hle_svc.c), is exactly mapped memory: IL2CPP's garbage collector scans that range from
    // its bottom, and with bionic's own stack the bottom of the reported range was not readable (SIGSEGV at main+0x2a59b4). A guard page sits below it.
    size_t ssz = 16 << 20, guard = 64 << 10;
    uint8_t *stk = mmap(NULL, ssz + guard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    pthread_attr_t at; pthread_attr_init(&at);
    if (stk != MAP_FAILED) { mprotect(stk, guard, PROT_NONE); pthread_attr_setstack(&at, stk + guard, ssz); } else pthread_attr_setstacksize(&at, ssz);
    pthread_t t; if (pthread_create(&t, &at, host_thread, NULL)) LOG("[RED] cannot start the host thread"); else pthread_detach(t);
    pthread_attr_destroy(&at);
    return 0;
}
// ---- NativeActivity 的壳：回调表、窗口标志与队列线程是它的事；引导交给上面的中性入口 ----
__attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity *act, void *saved, size_t saved_size) {
    (void)saved; (void)saved_size;
    int32_t dpi; int sdk; { AConfiguration *cfg = AConfiguration_new(); AConfiguration_fromAssetManager(cfg, act->assetManager); dpi = AConfiguration_getDensity(cfg); sdk = AConfiguration_getSdkVersion(cfg); AConfiguration_delete(cfg); }
    act->callbacks->onNativeWindowCreated = on_window_created; act->callbacks->onNativeWindowDestroyed = on_window_destroyed;
    act->callbacks->onInputQueueCreated = on_queue_created; act->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    act->callbacks->onPause = on_pause; act->callbacks->onResume = on_resume; act->callbacks->onWindowFocusChanged = on_window_focus; act->callbacks->onDestroy = on_destroy;
    ANativeActivity_setWindowFlags(act, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    g_na_act = act;   // kept before the started guard: a configuration change's new activity replaces the finishing one
    static int started; if (started++) return;   // a second onCreate (configuration change) keeps the running game
    JNIEnv *env = act->env;
    jclass activity_class = (*env)->GetObjectClass(env, act->clazz);
    if (activity_class) g_audio_menu_method = (*env)->GetMethodID(env, activity_class, "openAudioMenu", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);   // a shell without the audio menu leaves a pending exception; the next lookup would abort on it
    if (activity_class) g_exit_method = (*env)->GetMethodID(env, activity_class, "exitGame", "()V");   // the pause menu's Exit game (menu_exit); absent in the standalone shell
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) (*env)->DeleteLocalRef(env, activity_class);
    const char *root = act->externalDataPath ? act->externalDataPath : act->internalDataPath;
    {   // the launching intent may name another folder (a hosting app with several games in one package)
        const char *named = intent_data_root(env, act);
        if (named && named[0]) root = named;
    }
    if (dm_front_boot(root, act->internalDataPath, dpi, sdk, act->vm, env, act->clazz, act->assetManager)) return;
    dm_haptics_android_start(act->vm, act->env, act->clazz, atomic_load(&g_set_rumble)); dm_lan_android_start(act->vm, act->env, act->clazz);
    dm_front_input_start();
}
