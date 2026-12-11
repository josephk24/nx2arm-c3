// The pause menu's shared functionality (dm_menu.h). Host-level calls only — no ImGui, no
// SDL, no JNI, nothing platform-specific beyond what dm.h already abstracts.
#include "dm_menu.h"
#include "dm.h"          // dm_movie_hold, guest_clock_freeze_for, dm_host_shutdown
#include <stdio.h>

void dm_audio_suspend(int on);   // hle_audio.c (hle.h)

void dm_menu_hold(int on) {
    if (on) {   // hold_sync (front_android.c), the same order and the same release order
        dm_movie_hold(1);
        dm_audio_suspend(1);
        guest_clock_freeze_for(1, 1);
    } else {
        guest_clock_freeze_for(1, 0);
        dm_audio_suspend(0);
        dm_movie_hold(0);
    }
}

void dm_menu_quit(void) {
    dm_host_shutdown("the pause menu's Quit");
}

int dm_opmode(void); void dm_set_opmode(int m);   // hle_oe.c: 0 handheld, 1 docked

int dm_menu_opmode(void) { return dm_opmode(); }
void dm_menu_set_opmode(int m) {
    dm_set_opmode(m ? 1 : 0);
    dm_menu_setting_set("docked", dm_opmode() ? 1 : 0);   // persist the mode the game now runs in
}
