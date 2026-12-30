// Crysis 3: where the high minimap goes, the arithmetic alone (no game memory, no Vulkan): loader.c c3_hud3d_obs uses it, tests/test_c3_hudmap.py checks it.
//
// The game's HUD is a film, 800 x 576, shown on bent panels that hang in front of the camera. A panel is a mesh: each of its points has a place in space and a
// place on the film (u, v from 0 to 1). The Safe Area option moves the panels nearer or farther and the picture's shape changes where they fall, so a fixed place
// on the screen is right for one safe area and one shape only. Here the place of what a panel shows is worked out from the panel's own matrix, every time it is
// drawn, and the matrix is changed so that it lands where we want it: the minimap in the top left corner, always as big; the panels the game keeps in that
// corner (the tutorial's box, the video messages, the alien weapons' panel) under it, leaning as it does, so that nothing lies on the minimap and they look one with it.
#pragma once
#include <math.h>
#include <string.h>
#include <strings.h>

enum { C3H_BL, C3H_BLT, C3H_TL, C3H_TL2, C3H_N };   // objects/hud/: hud_bl.cgf the minimap, hud_bl_tac.cgf the same with the visor open, hud_tl.cgf and hud_tl2.cgf the top left corner
enum { C3H_PT = 5 };
typedef struct { int n; float p[C3H_PT][3]; } c3h_panel;   // the outermost points of what a panel shows, in the panel's own space

static inline int c3h_which(const char *file) {   // a mesh's file name -> the panel, or -1
    static const char *const N[C3H_N] = {"hud_bl.cgf", "hud_bl_tac.cgf", "hud_tl.cgf", "hud_tl2.cgf"};
    const char *b = file; for (const char *c = file; *c; c++) if (*c == '/' || *c == '\\') b = c + 1;
    for (int i = 0; i < C3H_N; i++) if (!strcasecmp(b, N[i])) return i;
    return -1;
}
static inline int c3h_ammo(const char *file) {   // the panels of the lower right corner: the weapon and its ammo, hud_br2.cgf its second sheet with an alien weapon
    const char *b = file; for (const char *c = file; *c; c++) if (*c == '/' || *c == '\\') b = c + 1;
    return !strcasecmp(b, "hud_br.cgf") || !strcasecmp(b, "hud_br2.cgf");
}
// What the panels show, as points of the film (AllInOne_HUD_3D.gfx): the minimap's frame, the THREAT label over it and the stance man beside it; the box at the top left
static inline const float (*c3h_film(int panel, int *n))[2] {
    static const float MAP[5][2] = {{8.4f, 351.5f}, {8.4f, 503.6f}, {240.7f, 326.9f}, {266.9f, 451.9f}, {266.9f, 502.5f}};
    static const float BOX[4][2] = {{569.6f, 214.4f}, {790.2f, 214.4f}, {790.2f, 302.5f}, {569.6f, 302.5f}};
    if (panel <= C3H_BLT) { *n = 5; return MAP; }
    *n = 4; return BOX;
}
// The place in space of the film's point (fx, fy): inside the triangle that shows it, or at the nearest place of the panel when none does. Returns how far that is, in points of the film
static inline float c3h_place(const float (*pos)[3], const float (*uv)[2], const unsigned *ix, int ni, int flip, float fx, float fy, float out[3]) {
    float best = 1e30f; out[0] = out[1] = out[2] = 0;
    for (int t = 0; t + 2 < ni; t += 3) {
        const unsigned v[3] = {ix[t], ix[t + 1], ix[t + 2]}; float q[3][2], w[3] = {0, 0, 0}, d;
        for (int k = 0; k < 3; k++) { q[k][0] = uv[v[k]][0] * 800.0f; q[k][1] = (flip ? 1.0f - uv[v[k]][1] : uv[v[k]][1]) * 576.0f; }
        float det = (q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * (q[1][1] - q[0][1]);
        if (fabsf(det) < 1e-3f) continue;
        float b1 = ((fx - q[0][0]) * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * (fy - q[0][1])) / det, b2 = ((q[1][0] - q[0][0]) * (fy - q[0][1]) - (fx - q[0][0]) * (q[1][1] - q[0][1])) / det;
        if (b1 >= 0 && b2 >= 0 && b1 + b2 <= 1) { w[0] = 1 - b1 - b2; w[1] = b1; w[2] = b2; d = 0; }
        else { d = 1e30f;   // outside: the nearest place on the triangle's sides
            for (int k = 0; k < 3; k++) { int j = (k + 1) % 3; float ex = q[j][0] - q[k][0], ey = q[j][1] - q[k][1], l = ex * ex + ey * ey, s = l > 0 ? ((fx - q[k][0]) * ex + (fy - q[k][1]) * ey) / l : 0;
                s = s < 0 ? 0 : s > 1 ? 1 : s; float gx = q[k][0] + ex * s - fx, gy = q[k][1] + ey * s - fy, r = sqrtf(gx * gx + gy * gy);
                if (r < d) { d = r; w[0] = w[1] = w[2] = 0; w[k] = 1 - s; w[j] = s; } } }
        if (d < best) { best = d; for (int c = 0; c < 3; c++) out[c] = w[0] * pos[v[0]][c] + w[1] * pos[v[1]][c] + w[2] * pos[v[2]][c]; if (d == 0) break; }
    }
    return best;
}
// Which way up the film is on a panel: the panels' z goes up and the picture stands upright, so the film's y goes down as z does. 1: v counts from the film's bottom
static inline int c3h_flip(const float (*pos)[3], const float (*uv)[2], int nv) {
    float mz = 0, mv = 0, c = 0; for (int i = 0; i < nv; i++) { mz += pos[i][2] / nv; mv += uv[i][1] / nv; }
    for (int i = 0; i < nv; i++) c += (pos[i][2] - mz) * (uv[i][1] - mv);
    return c > 0;
}
// How far a draw's box is from a panel's (both in the panels' own space), the farthest of its six sides
static inline float c3h_off(const float lo[3], const float hi[3], const float plo[3], const float phi[3]) {
    float d = 0; for (int i = 0; i < 3; i++) d = fmaxf(d, fmaxf(fabsf(lo[i] - plo[i]), fabsf(hi[i] - phi[i]))); return d;
}
static inline float c3h_measure(c3h_panel *o, int panel, const float (*pos)[3], const float (*uv)[2], const unsigned *ix, int ni, int flip) {   // returns how far its points are from the panel, all together
    int n; const float (*f)[2] = c3h_film(panel, &n); float miss = 0; o->n = n;
    for (int i = 0; i < n; i++) miss += c3h_place(pos, uv, ix, ni, flip, f[i][0], f[i][1], o->p[i]);
    return miss;
}
// M: panel -> screen, four rows (x, y, z, w). ys: 1 with the screen's y up (NVN's upper left mode), -1 down. s: the panel's points on the screen, in parts of the picture (y down)
static inline int c3h_points(const float M[16], const c3h_panel *q, float ys, float s[C3H_PT][2]) {
    if (q->n < 1) return 0;
    for (int i = 0; i < q->n; i++) {
        const float *p = q->p[i]; float c[4]; for (int r = 0; r < 4; r++) c[r] = M[4 * r] * p[0] + M[4 * r + 1] * p[1] + M[4 * r + 2] * p[2] + M[4 * r + 3];
        if (!(c[3] > 1e-4f)) return 0;   // behind the camera
        s[i][0] = (1 + c[0] / c[3]) * 0.5f; s[i][1] = (1 - ys * c[1] / c[3]) * 0.5f;
    }
    return 1;
}
static inline int c3h_bounds(const float s[C3H_PT][2], int n, float b[4]) {   // left, top, right, bottom; 0: not a panel's size
    b[0] = b[1] = 1e30f; b[2] = b[3] = -1e30f;
    for (int i = 0; i < n; i++) { b[0] = fminf(b[0], s[i][0]); b[1] = fminf(b[1], s[i][1]); b[2] = fmaxf(b[2], s[i][0]); b[3] = fmaxf(b[3], s[i][1]); }
    return b[2] - b[0] > 0.01f && b[3] - b[1] > 0.01f && b[2] - b[0] < 3 && b[3] - b[1] < 3;
}
static inline int c3h_box(const float M[16], const c3h_panel *q, float ys, float b[4]) {
    float s[C3H_PT][2]; b[0] = b[1] = b[2] = b[3] = 0; return c3h_points(M, q, ys, s) && c3h_bounds((const float (*)[2])s, q->n, b);
}
// Where they go, in points of a picture 1080 high, at the size of 80 %
#define C3H_X 40.0f       // the minimap's left edge
#define C3H_Y 8.0f        // its top (the THREAT label)
#define C3H_WIDE 308.0f   // its width, about: it depends a little on the safe area
#define C3H_HIGH 207.0f   // its height
#define C3H_LEAN -0.225f  // how its lower edge goes up to the right (down is positive), about
#define C3H_PGAP 10.0f    // the other panels: this much under the minimap's lower edge,
#define C3H_PWIDE 262.0f  // and this wide: up to the stance man
static inline void c3h_map_default(float aspect, float size, float b[4]) {   // the minimap's place while its panel has not been met yet
    float k = size / 80.0f, h = 1080.0f, w = h * aspect; b[0] = C3H_X / w; b[1] = C3H_Y / h; b[2] = (C3H_X + C3H_WIDE * k) / w; b[3] = (C3H_Y + C3H_HIGH * k) / h;
}
// T puts a panel there: x' = T[0] x + T[1], y' = T[0] y + T[2] + T[3] x on the screen (-1 to 1): one scale both ways, so nothing is squashed, and a lean (T[3], 0 for the minimap)
static inline void c3h_move(const float T[4], float ys, const float p[2], float o[2]) {   // where a point (parts of the picture, y down) goes
    float x = 2 * p[0] - 1, y = ys * (1 - 2 * p[1]); o[0] = (1 + T[0] * x + T[1]) * 0.5f; o[1] = (1 - ys * (T[0] * y + T[2] + T[3] * x)) * 0.5f;
}
static inline int c3h_fit(const float b[4], float aspect, float size, float ys, float T[4]) {   // the minimap, from its box b: to its corner
    if (!(aspect > 0.5f && aspect < 5)) return 0;
    float k = size / 80.0f, h = 1080.0f, w = h * aspect, s = C3H_HIGH * k / h / (b[3] - b[1]); if (!(s > 0.1f && s < 10)) return 0;
    T[0] = s; T[1] = 2 * C3H_X / w - 1 + s - 2 * s * b[0]; T[2] = ys * (1 - 2 * C3H_Y / h - s + 2 * s * b[1]); T[3] = 0; return 1;
}
static inline void c3h_low_default(float aspect, float size, float low[3]) { float b[4]; c3h_map_default(aspect, size, b); low[0] = b[0]; low[1] = b[3]; low[2] = C3H_LEAN; }
static inline void c3h_low(const float s[C3H_PT][2], const float T[4], float aspect, float ys, float low[3]) {   // the minimap's lower left corner where it goes, and how its lower edge leans (points 1 and 4 of the film)
    float a[2], b[2]; c3h_move(T, ys, s[1], a); c3h_move(T, ys, s[4], b); low[0] = a[0]; low[1] = a[1];
    float d = (b[0] - a[0]) * aspect; low[2] = d > 0.01f ? fmaxf(-0.5f, fminf(0.5f, (b[1] - a[1]) / d)) : C3H_LEAN;
}
// The game's top left panels: under the minimap, as if they were one with it. They lean the other way there (they were made for that corner), so the lean is changed: their upper edge
// goes along the minimap's lower edge. s: their four corners as the game draws them
static inline int c3h_under(const float s[C3H_PT][2], const float low[3], float aspect, float size, float ys, float T[4]) {
    if (!(aspect > 0.5f && aspect < 5)) return 0;
    float k = size / 80.0f, d = (s[1][0] - s[0][0]) * aspect; if (!(d > 0.02f)) return 0;
    float z = C3H_PWIDE * k / 1080 / d, lean = (low[2] - (s[1][1] - s[0][1]) / d) * z * aspect; if (!(z > 0.1f && z < 10) || !(fabsf(lean) < 20)) return 0;   // y' = z y + lean x + ... in parts of the picture
    float dx = low[0] - z * s[0][0], dy = low[1] + C3H_PGAP * k / 1080 - z * s[0][1] - lean * s[0][0];
    T[0] = z; T[1] = z - 1 + 2 * dx; T[2] = ys * (1 - z - lean - 2 * dy); T[3] = -ys * lean; return 1;
}
static inline void c3h_away(float M[16]) { for (int c = 0; c < 4; c++) M[c] += 8 * M[12 + c]; }   // a panel not shown: four pictures to the right, out of sight
static inline void c3h_apply(float M[16], const float T[4]) { for (int c = 0; c < 4; c++) { float x = M[c]; M[c] = T[0] * x + T[1] * M[12 + c]; M[4 + c] = T[0] * M[4 + c] + T[3] * x + T[2] * M[12 + c]; } }
