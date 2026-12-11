// Linux stand-in for the Lossless Scaling DLL's shader reader (android/lossless_dll.c): the frame-generation pass is Android-only (the
// player imports the DLL in the app), but the shared gfx_vk_lsfg.c links on Linux too. No DLL here: no shader set, so frame generation
// stays off. On Linux builds only (android/build.py takes dm/linux/*.c).
#include "lossless_dll.h"
int lsfg_dll_shaders(const void *data, size_t size, unsigned offset, lsfg_shader shaders[LSFG_SHADER_COUNT]) { (void)data; (void)size; (void)offset; (void)shaders; return 0; }
