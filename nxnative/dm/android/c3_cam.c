// nx2arm-c3: Crysis 3 Remastered's Direct look: the finger turns the game's own view instead of the emulated gyroscope.
//
// CPlayerRotation::Process (main+0x179b670, update 1.3.0) makes a character's view once a frame from the turn asked for in that frame: the stick's, the gyroscope's, the scenes'
// pulls and the aim assistance's. The gate at main+0x179b918 (loader.c c3_look_install) stops there once all of those are in, before the game's own limits (how far up and down, a
// mounted gun's arc, slower when stunned) and before the turn goes into the view. The finger's turn is added to the player's there, so the game treats it as its own. The view's
// owner is in the gate's registers: nothing is looked for or learnt, and it works from the first frame after a start, a load or a death.
//
// Until 27/12/2026 a thread searched the whole memory for the view's angles and wrote into them: in 50 sessions' logs it took 14 s in the middle of the cases after a start or a load,
// over 30 s one time in three, and four sessions never got it. A write that fell between the game's own read and write was lost, too.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "dm.h"
#include "game_profile.h"

int dm_c3_dlook_add(double ax, double ay, int on);
int dm_c3_dlook_state(void);
void dm_c3_dlook_tick(int on);
void dm_c3_dlook_set_ratios(double ry, double rp);
int dm_c3_dlook_ratios(double *ry, double *rp);
#if DM_GAME_PROGRAM_ID == 0x0100CD3010AE2000ull
uint32_t dm_c3_ctx_mask(void) __attribute__((weak));   // loader.c: ~0u in play
int dm_menu_state(void) __attribute__((weak));   // front_android.c: -1 while the overlay's menu is shut
void dm_c3_look_obs(const uint64_t *regs);

// CPlayerRotation: its CPlayer; the view's angles and the frame's turn, up and left (rad). CPlayer: 1 for the one on this phone, 0 for every other character; the entity it is tied to (a
// vehicle; 0: on foot); the zoom (SActorParams::viewFoVScale: the camera's field of view is cl_fov times it; 1 none, smaller closer; the iron sights write it, main+0x19978c8, the camera reads it, main+0x17aa160); three states in which the game drops every turn by itself (CPlayer::PrePhysicsUpdate, main+0x1777240: a silent kill, for one)
enum { ROT_PLAYER = 0x10, ROT_VIEW_UP = 0x18, ROT_VIEW_LEFT = 0x20, ROT_UP = 0xdc, ROT_LEFT = 0xe4, PL_CLIENT = 0x3c, PL_FOV = 0x98c, PL_TIED = 0xb60, PL_HELD1 = 0x11f2, PL_HELD2 = 0x1622, PL_HELD3 = 0x16b4 };
#define GAP 500000000ll   // ns without the player's view being made (a load, a menu, a film): what the finger did before it is dropped, and the finger goes to the gyroscope
static _Atomic int64_t g_turn[2];   // the finger's turn the game has not taken yet, 1e-9 rad: [0] up, [1] left
static _Atomic int64_t g_seen;      // when the game last made the player's view, 0: not yet
static _Atomic int g_on, g_tied;    // on (always, but for env.txt's DM_C3_DLOOK=0); the player is in a vehicle
static double g_ratio[2] = {6.4860, 7.3368};   // the view's turn (rad) for a full turn of the finger: [0] up / down, [1] left / right. Learnt on a phone from the gyroscope's way, so both feel the same

static int64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }
static int in_play(void) { return dm_c3_ctx_mask && dm_c3_ctx_mask() == ~0u && !(dm_menu_state && dm_menu_state() >= 0); }   // not under the menu or the layout editor
static int ready(void) { return !atomic_load(&g_tied) && mono() - atomic_load(&g_seen) < GAP && atomic_load(&g_seen) != 0; }
static float rd(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
static void add(uint8_t *p, double v) { float f = (float)(rd(p) + v); memcpy(p, &f, 4); }

static void look_log(const uint8_t *rot, int state, int64_t gap, double up, double left) {   // on the game's thread: what changed, and now and then what was asked against what the view did
    static const char *const S[3] = {"the player's view is within the finger's reach", "in a vehicle: the finger works through the gyroscope", "the game holds the view (a kill or a scene): the finger waits"};
    static int was = -1, n, m; static double ask[2], did[2], pv[2]; static int64_t t0;
    double v[2] = {rd(rot + ROT_VIEW_UP), rd(rot + ROT_VIEW_LEFT)};
    if (gap < 0 || gap > GAP) { if (n < 60) { n++; if (gap < 0) LOG("[c3dlook] %s, from the first frame", S[state]); else LOG("[c3dlook] %s (again after %.1f s)", S[state], (double)gap / 1e9); } was = state; ask[0] = ask[1] = did[0] = did[1] = 0; t0 = 0; }
    else {
        if (state != was) { was = state; if (n < 60) { n++; LOG("[c3dlook] %s", S[state]); } }
        did[0] += v[0] - pv[0]; did[1] += remainder(v[1] - pv[1], 2 * M_PI);   // the last frame's turn, whoever asked for it
    }
    pv[0] = v[0]; pv[1] = v[1];
    int64_t now = mono(); if (!t0) t0 = now;
    if (now - t0 > 5000000000ll) {
        if (m < 12 && fabs(ask[0]) + fabs(ask[1]) > 0.3) { m++; LOG("[c3dlook] in %.0f s the finger asked %+.2f up, %+.2f left (rad); the view turned %+.2f, %+.2f", (double)(now - t0) / 1e9, ask[0], ask[1], did[0], did[1]); }
        ask[0] = ask[1] = did[0] = did[1] = 0; t0 = now;
    }
    ask[0] += up; ask[1] += left;
}
// The user: a sniper rifle could not be aimed: the finger turned the view as fast through a scope as without one. Through a scope the turn goes down with the field of view, so the picture moves
// about as much under the finger as with plain sights; those (down to ZOOM_PLAIN) keep the speed they had, the Aim sensitivity set on them stays right. The phone's turn the same (front_android.c motion_feed)
#define ZOOM_PLAIN 0.6
static double zoom_k(const uint8_t *pl) {
    float z; memcpy(&z, pl + PL_FOV, 4); if (!(z > 0.02f && z < 4.f)) return 1;   // nothing a camera has: left alone
    double k = z < ZOOM_PLAIN ? z / ZOOM_PLAIN : 1;
    static float last = 1, told = 1; static int n; if (n < 24 && z == last && fabsf(z - told) > 0.02f) { n++; told = z; LOG("[c3dlook] zoom: the field of view x %.2f, the finger's turn x %.2f", z, k); } last = z;
    return k;
}
void dm_c3_ammo_name(char *, int) __attribute__((weak));   // loader.c
static void zoom_log(const uint8_t *rot, const uint8_t *pl, double k, double up, double left, int64_t now) {   // through a scope, a line a second: the finger's turn, the game's own (recoil, sway, aim assistance, a hit) and the view's; 40 at most
    static double f[2], g[2], d[2], pv[2], way; static int64_t t0; static int n, on; float z, gu, gl; memcpy(&z, pl + PL_FOV, 4); memcpy(&gu, rot + ROT_UP, 4); memcpy(&gl, rot + ROT_LEFT, 4);
    double v[2] = {rd(rot + ROT_VIEW_UP), rd(rot + ROT_VIEW_LEFT)};
    if (n >= 40 || !(z > 0.02f && z < 0.9f)) { on = 0; return; }
    if (!on) { on = 1; t0 = now; f[0] = f[1] = g[0] = g[1] = d[0] = d[1] = way = 0; } else { d[0] += v[0] - pv[0]; d[1] += remainder(v[1] - pv[1], 2 * M_PI); }
    pv[0] = v[0]; pv[1] = v[1];
    if (now - t0 >= 1000000000ll) {   // before this frame's turn goes into the sums: the view shows it at the next
        if (way > 0.002) { char nm[48] = ""; if (dm_c3_ammo_name) dm_c3_ammo_name(nm, sizeof nm); n++;
            LOG("[c3dlook] scope: %s, field of view x %.2f, turn x %.2f; in %.1f s (degrees, up left) finger and phone %+.2f %+.2f, moved in all %.2f; the game's own %+.2f %+.2f; the view %+.2f %+.2f", nm, z, k, (double)(now - t0) / 1e9, f[0] * 57.2958, f[1] * 57.2958, way * 57.2958, g[0] * 57.2958, g[1] * 57.2958, d[0] * 57.2958, d[1] * 57.2958); }
        t0 = now; f[0] = f[1] = g[0] = g[1] = d[0] = d[1] = way = 0; }
    f[0] += up; f[1] += left; g[0] += gu; g[1] += gl; way += hypot(up, left);
}
void dm_c3_look_obs(const uint64_t *regs) {   // main+0x179b918, once a frame for every character: x19 the CPlayerRotation
    uint8_t *rot = (uint8_t *)(uintptr_t)regs[19], *pl; memcpy(&pl, rot + ROT_PLAYER, sizeof pl);
    if (!pl || pl[PL_CLIENT] != 1) return;
    int64_t now = mono(), was = atomic_exchange(&g_seen, now); uint32_t tied; memcpy(&tied, pl + PL_TIED, 4); atomic_store(&g_tied, tied != 0);
    double up = (double)atomic_exchange(&g_turn[0], 0) * 1e-9, left = (double)atomic_exchange(&g_turn[1], 0) * 1e-9;
    int state = tied ? 1 : pl[PL_HELD1] || pl[PL_HELD2] || pl[PL_HELD3] ? 2 : 0;
    if (state || now - was > GAP) up = left = 0;
    { double k = zoom_k(pl); up *= k; left *= k; zoom_log(rot, pl, k, up, left, now); }
    look_log(rot, state, was ? now - was : -1, up, left);   // before the turn goes in: the view as the last frame left it
    if (up != 0) add(rot + ROT_UP, up);
    if (left != 0) add(rot + ROT_LEFT, left);
}
int dm_c3_dlook_add(double ax, double ay, int on) {   // front_android.c: the finger's turn (rev: ax up / down, ay left / right). 1: the game's view takes it, 0: the caller feeds the gyroscope
    atomic_store(&g_on, on);
    if (!on || !ready() || !in_play()) return 0;
    atomic_fetch_add(&g_turn[0], llround(ax * g_ratio[0] * 1e9)); atomic_fetch_add(&g_turn[1], llround(ay * g_ratio[1] * 1e9)); return 1;
}
// 1 while the game stands still, so the phone's turn must not reach its sensor: it would take the whole of it at once when it goes on (measured: the view jumped 5 to 64 degrees each time
// the menu was shut). Our menu and the layout editor; the game's own pause and loads, when no view is made any more. 0.2 s longer, until the game has read the sensor again
int dm_c3_view_still(void) {
    static _Atomic int64_t until; int64_t now = mono(), seen = atomic_load(&g_seen);
    int still = (dm_menu_state && dm_menu_state() >= 0) || (seen && now - seen > 100000000ll && dm_c3_ctx_mask && dm_c3_ctx_mask() != ~0u);
    if (still) atomic_store(&until, now + 200000000ll);
    return still || now < atomic_load(&until);
}
int dm_c3_dlook_state(void) { return !atomic_load(&g_on) ? 0 : ready() ? 1 : 2; }   // gfx_vk_present.c's counter: 0 switched off, 1 the finger turns the view, 2 the gyroscope meanwhile (a vehicle, a load)
void dm_c3_dlook_tick(int on) { atomic_store(&g_on, on); }   // front_android.c, with each gyroscope sample
void dm_c3_dlook_set_ratios(double ry, double rp) {   // front_android.c, from settings.txt (c3dlr=). A full turn of the finger is about one of the view (2 pi): anything far from it was learnt wrong
    if (ry > 3 && ry < 14 && rp > 3 && rp < 14) { g_ratio[1] = ry; g_ratio[0] = rp; } else LOG("[c3dlook] c3dlr=%.2f,%.2f is not a view's turn: %.2f and %.2f used", ry, rp, g_ratio[1], g_ratio[0]);
}
int dm_c3_dlook_ratios(double *ry, double *rp) { *ry = g_ratio[1]; *rp = g_ratio[0]; return 1; }
#else
int dm_c3_dlook_add(double ax, double ay, int on) { (void)ax; (void)ay; (void)on; return 0; }
int dm_c3_dlook_state(void) { return 0; }
int dm_c3_view_still(void) { return 0; }
void dm_c3_dlook_tick(int on) { (void)on; }
void dm_c3_dlook_set_ratios(double ry, double rp) { (void)ry; (void)rp; }
int dm_c3_dlook_ratios(double *ry, double *rp) { (void)ry; (void)rp; return 0; }
#endif
