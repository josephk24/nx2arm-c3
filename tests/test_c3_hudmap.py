"""Crysis 3's high minimap: its arithmetic (nxnative/dm/host/c3_hudmap.h) on made-up HUD panels, for every safe area, picture shape and size."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cc_cache import compile_cached  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

CODE = r'''
#include "c3_hudmap.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { NX = 5, NY = 4 };
static float pos[NX * NY][3], uv[NX * NY][2]; static unsigned ix[(NX - 1) * (NY - 1) * 6]; static int ni;
// a bent sheet that shows the film from (fx0, fy0) to (fx1, fy1), its middle at (cx, 1, cz) in front of the camera (x right, y forward, z up), its left side nearer, as the real ones
static void sheet(float fx0, float fy0, float fx1, float fy1, float cx, float cz, float wide, float turn, int flip) {
    ni = 0;
    for (int j = 0; j < NY; j++) for (int i = 0; i < NX; i++) {
        float s = (float)i / (NX - 1), t = (float)j / (NY - 1), high = wide * (fy1 - fy0) / (fx1 - fx0), a = (s - 0.5f) * wide;
        float *p = pos[j * NX + i]; p[0] = cx + a * cosf(turn); p[1] = 1 + a * sinf(turn) + 0.05f * a * a / wide; p[2] = cz + (0.5f - t) * high;
        uv[j * NX + i][0] = (fx0 + (fx1 - fx0) * s) / 800; float v = (fy0 + (fy1 - fy0) * t) / 576; uv[j * NX + i][1] = flip ? 1 - v : v;
        if (i && j) { unsigned d = j * NX + i, q[6] = {d - NX - 1, d - NX, d, d - NX - 1, d, d - 1}; memcpy(ix + ni, q, sizeof q); ni += 6; } }
}
static void matrix(float M[16], float aspect, float back, float ys) {   // the panel pushed back by the safe area, a 55 degree lens
    float f = 1 / tanf(0.5f * 55 * 3.14159265f / 180); memset(M, 0, 64);
    M[0] = f / aspect; M[6] = ys * f; M[9] = 1; M[11] = back - 0.1f; M[13] = 1; M[15] = back;
}
static int near(float a, float b, float e) { return fabsf(a - b) <= e; }
int main(void) {
    CHECK(c3h_which("objects/hud/hud_bl.cgf") == C3H_BL && c3h_which("Objects\\HUD\\HUD_BL_TAC.CGF") == C3H_BLT && c3h_which("hud_tl.cgf") == C3H_TL && c3h_which("objects/hud/hud_tl2.cgf") == C3H_TL2);
    CHECK(c3h_which("objects/hud/cw2_hud_bl.cgf") < 0 && c3h_which("objects/hud/hud_br.cgf") < 0 && c3h_which("") < 0);
    static const float ASPECT[] = {20 / 9.f, 16 / 9.f, 1.6f, 21 / 9.f, 4 / 3.f}, BACK[] = {0, 0.05f, 0.15f, 0.3f, 0.75f}, SIZE[] = {70, 80, 90, 100}; int n = 0;
    for (int flip = 0; flip < 2; flip++) {
        c3h_panel map, box, up, no; float m0, m1;
        sheet(4, 322, 272, 512, -0.62f, -0.36f, 0.34f, 0.6f, flip);
        m0 = c3h_measure(&map, C3H_BL, (const float (*)[3])pos, (const float (*)[2])uv, ix, ni, flip); m1 = c3h_measure(&no, C3H_BL, (const float (*)[3])pos, (const float (*)[2])uv, ix, ni, !flip);
        CHECK(m0 < 0.1f && m1 > 100 && map.n == 5);   // the wrong way up is far off
        float in[3]; CHECK(c3h_place((const float (*)[3])pos, (const float (*)[2])uv, ix, ni, flip, 138, 417, in) == 0);   // the film's middle is the sheet's middle
        CHECK(near(in[0], -0.62f, 2e-3f) && near(in[2], -0.36f, 2e-3f));
        CHECK(near(c3h_place((const float (*)[3])pos, (const float (*)[2])uv, ix, ni, flip, 4 - 30, 322 - 40, up.p[0]), 50, 0.1f) && near(up.p[0][0], pos[0][0], 1e-4f) && near(up.p[0][2], pos[0][2], 1e-4f));   // outside: the nearest corner
        sheet(564, 208, 796, 356, -0.6f, 0.34f, 0.3f, 0.6f, flip);
        CHECK(c3h_measure(&box, C3H_TL, (const float (*)[3])pos, (const float (*)[2])uv, ix, ni, flip) < 0.1f && box.n == 4);
        for (int ys = -1; ys < 2; ys += 2) for (unsigned a = 0; a < 5; a++) for (unsigned k = 0; k < 5; k++) for (unsigned z = 0; z < 4; z++) {
            float A = ASPECT[a], M[16], b[4], T[4], s[C3H_PT][2], o[C3H_PT][2], again[C3H_PT][2], to[4], low[3], W = 1080 * A, S = SIZE[z] / 80, wide = C3H_PWIDE;
            matrix(M, A, BACK[k], (float)ys); CHECK(c3h_points(M, &map, (float)ys, s) && c3h_bounds((const float (*)[2])s, map.n, b)); CHECK(b[1] + b[3] > 1);   // the game's own place is low
            CHECK(c3h_fit(b, A, SIZE[z], (float)ys, T)); c3h_low((const float (*)[2])s, T, A, (float)ys, low); c3h_apply(M, T); CHECK(c3h_points(M, &map, (float)ys, again) && c3h_bounds((const float (*)[2])again, map.n, to));
            for (int i = 0; i < map.n; i++) { c3h_move(T, (float)ys, s[i], o[i]); CHECK(near(o[i][0], again[i][0], 2e-4f) && near(o[i][1], again[i][1], 2e-4f)); }   // where it says the points go is where they go
            CHECK(near(to[0] * W, C3H_X, 0.6f) && near(to[1] * 1080, C3H_Y, 0.6f) && near((to[3] - to[1]) * 1080, C3H_HIGH * S, 0.6f));   // the corner, and as big, whatever the safe area and the shape
            CHECK(near((to[2] - to[0]) / (to[3] - to[1]), (b[2] - b[0]) / (b[3] - b[1]), 2e-3f) && near(low[0], again[1][0], 2e-4f) && near(low[1], again[1][1], 2e-4f));   // not squashed
            matrix(M, A, BACK[k], (float)ys); CHECK(c3h_points(M, &box, (float)ys, s) && c3h_bounds((const float (*)[2])s, box.n, b)); CHECK(b[1] + b[3] < 1 && s[1][1] > s[0][1]);   // high, and leaning down to the right
            CHECK(c3h_under((const float (*)[2])s, low, A, SIZE[z], (float)ys, T)); c3h_apply(M, T); CHECK(c3h_points(M, &box, (float)ys, again));
            for (int i = 0; i < box.n; i++) { c3h_move(T, (float)ys, s[i], o[i]); CHECK(near(o[i][0], again[i][0], 3e-4f) && near(o[i][1], again[i][1], 3e-4f)); }
            CHECK(near(again[0][0], low[0], 3e-4f) && near((again[0][1] - low[1]) * 1080, C3H_PGAP * S, 0.6f) && near((again[1][0] - again[0][0]) * W, wide * S, 0.6f));   // under the minimap's lower left corner
            CHECK(near((again[1][1] - again[0][1]) / ((again[1][0] - again[0][0]) * A), low[2], 2e-3f));   // leaning as the minimap's lower edge
            for (int i = 0; i < box.n; i++) CHECK((again[i][1] - (low[1] + low[2] * (again[i][0] - low[0]) * A)) * 1080 > C3H_PGAP * S - 0.8f);   // never on the minimap
            CHECK(near(again[3][0], again[0][0], 2e-2f) && again[3][1] > again[0][1] && again[2][1] > again[1][1]);   // upright
            n++; }
    }
    {   // the game's own top left panel (hud_tl.cgf, as a phone's log gave it) with the tutorial's box on it, and the boxes of four of its panels: one matrix for all, so a draw is known by its box
        static const float P[12][3] = {{-0.4707f, -0.0705f, 0.3337f}, {-0.5088f, -0.1025f, 0.3337f}, {-0.5088f, -0.1025f, 0.1823f}, {-0.4707f, -0.0705f, 0.1823f}, {-0.5449f, -0.1370f, 0.1823f}, {-0.4299f, -0.0411f, 0.3337f},
            {-0.5449f, -0.1370f, 0.3337f}, {-0.4299f, -0.0411f, 0.1823f}, {-0.5825f, -0.1708f, 0.1823f}, {-0.5825f, -0.1708f, 0.3337f}, {-0.3967f, -0.0180f, 0.1823f}, {-0.3967f, -0.0180f, 0.3337f}};
        static const float F[12][2] = {{706, 211}, {659, 211}, {659, 371}, {706, 371}, {612, 371}, {757, 211}, {612, 211}, {757, 371}, {556, 371}, {556, 211}, {802, 371}, {802, 211}};
        static const unsigned X[30] = {9, 8, 6, 6, 8, 4, 6, 4, 1, 1, 4, 2, 1, 2, 0, 0, 2, 3, 0, 3, 5, 5, 3, 7, 5, 7, 11, 11, 7, 10};
        static const float BB[4][6] = {{-0.583f, -0.171f, 0.182f, -0.397f, -0.018f, 0.334f}, {0.393f, -0.168f, -0.166f, 0.572f, -0.020f, 0.005f}, {-0.581f, -0.167f, -0.357f, -0.355f, 0.001f, -0.159f}, {0.368f, -0.158f, -0.357f, 0.565f, -0.023f, -0.209f}};
        float u[12][2], w[12][2], lo[3] = {9, 9, 9}, hi[3] = {-9, -9, -9}; for (int i = 0; i < 12; i++) { u[i][0] = w[i][0] = F[i][0] / 800; u[i][1] = F[i][1] / 576; w[i][1] = 1 - u[i][1]; for (int c = 0; c < 3; c++) { lo[c] = fminf(lo[c], P[i][c]); hi[c] = fmaxf(hi[c], P[i][c]); } }
        CHECK(!c3h_flip(P, (const float (*)[2])u, 12) && c3h_flip(P, (const float (*)[2])w, 12));
        CHECK(c3h_off(lo, hi, BB[0], BB[0] + 3) < 0.001f); for (int i = 1; i < 4; i++) CHECK(c3h_off(lo, hi, BB[i], BB[i] + 3) > 0.3f);
        c3h_panel q; CHECK(c3h_measure(&q, C3H_TL, P, (const float (*)[2])u, X, 30, 0) == 0 && c3h_measure(&q, C3H_BL, P, (const float (*)[2])u, X, 30, 0) > 1500);   // the tutorial's box is on it, the minimap is not
    }
    float M[16] = {0}, b[4], T[4], low[3]; c3h_panel p = {1, {{0, 0, 0}}}; CHECK(!c3h_box(M, &p, 1, b));   // behind the camera: left alone
    float flat[4] = {0.1f, 0.7f, 0.3f, 0.9f}, thin[C3H_PT][2] = {{0.1f, 0.1f}, {0.1f, 0.2f}, {0.1f, 0.3f}, {0.1f, 0.4f}}; CHECK(!c3h_fit(flat, 0, 80, 1, T)); c3h_low_default(2, 80, low); CHECK(!c3h_under((const float (*)[2])thin, low, 2, 80, 1, T));
    printf("%d places\n", n); return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class HudMap(unittest.TestCase):
    def test_same_corner_whatever_the_safe_area_and_the_shape(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 'hudmap.c', Path(d) / 'hudmap'
            src.write_text(CODE, encoding='utf-8')
            r = compile_cached('cc', ['-std=gnu17', '-Wall', '-Werror', '-Wno-misleading-indentation', '-I', ROOT / 'nxnative/dm/host'], src, exe, ['-lm'])
            self.assertEqual(r.returncode, 0, r.stderr)
            out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual((out.returncode, out.stderr), (0, ''), out.stdout)
            self.assertEqual(out.stdout, '400 places\n')


if __name__ == '__main__':
    unittest.main()
