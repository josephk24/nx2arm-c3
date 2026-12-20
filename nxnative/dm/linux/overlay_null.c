// Linux stand-ins for the overlay hooks whose defaults live in android/gfx_vk_present.c: the null host links no gfx_vk*.c. The values match those defaults, so a
// headless tool sees no overlay and the normal Vulkan build keeps the same behaviour. On Linux builds only (android/build.py takes dm/linux/*.c).
#include "overlay_layout.h"

float dm_overlay_scale(void) { return 1; }
int dm_overlay_layout(void) { return 0; }
int dm_overlay_off(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
int dm_external_active(void) { return 0; }
int dm_overlay_dpi(void) { return 0; }
int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) { (void)layout; (void)ctl; (void)x; (void)y; *s = 1; return 0; }
int dm_menu_audio_available(void) { return 0; }
int dm_menu_lossless_import_available(void) { return 0; }
int dm_menu_lang_available(void) { return 0; }
