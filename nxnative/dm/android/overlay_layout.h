// Android port: the on-screen gamepad's layout, shared by the touch handling (front_android.c) and its drawing (gfx_vk_present.c, with the app's theme: overlay_theme.c).
// Two layouts, the tablet's and the phone's (dm/android/overlay_default.tsv): a control's centre is x window heights from its anchor (the left edge, the middle
// or the right edge: a thumb reaches as far from the edge on any width) and y of the window's height down; its size is in window heights (round controls stay round)
#pragma once
#include <math.h>
#include <stdlib.h>
#include <string.h>   // (patch-c3hub1: ov_c3_wheel_item)
#include "dm_input.h"
// patch-c3act1 (NxBridge, Crysis 3): the action buttons' bits, past the 16 Switch buttons (overlay_default.tsv grenade, nightvis, weaponmenu); front_android.c
// takes them out before the game's input and plays them: GRANATA = X twice, NANOVISIONE = Up held, MENU ARMA = Minus kept held until touched again
#define DM_C3_BTN_GRENADE (1u << 16)
#define DM_C3_BTN_NIGHTVIS (1u << 17)
#define DM_C3_BTN_WEAPONMENU (1u << 18)
#define DM_C3_MACROS (DM_C3_BTN_GRENADE | DM_C3_BTN_NIGHTVIS | DM_C3_BTN_WEAPONMENU)
#define DM_C3_BTN_USE (1u << 19)   // (patch-c3sep2) the USA hand's own place in the editor (overlay_default.tsv usa): never sent to the game
#define DM_C3_BTN_WHEEL (1u << 20)   // (patch-c3wheel1) the actions' wheel (overlay_default.tsv ruota): never sent to the game, front_android.c plays the action chosen
#define DM_C3_SHOW_STICK_L (1u << 24)   // (patch-c3sep1) not a button: in loader.c dm_c3_ctx_mask, the context's pad shows the left stick
// The overlay's UI language (implemented in front_android.c: DM_UI_LANG=zh|en, else device locale).
int dm_ui_zh(void);
int dm_ui_it(void);   // nx2arm-c3: Italian, the player's choice (the Game tab's Language row, settings.txt lang_it=1; DM_UI_LANG=it forces it); English otherwise
// nx2arm-c3: the Italian of the overlay's English texts, one table (the English stays the key; a text with no row stays English)
static inline const char *tr_it(const char *en) {
    static const char *const T[][2] = {
        {"Show gamepad", "Mostra gamepad"}, {"Opacity", "Opacit\xc3\xa0 gamepad"}, {"Edit layout", "Modifica layout"}, {"Run distance", "Distanza corsa"}, {"Gyroscope", "Giroscopio"}, {"Gyro sensitivity", "Sensibilit\xc3\xa0 giroscopio"}, {"Gyro aim sensitivity", "Giroscopio in mira"}, {"Touch keys", "Tasti touch"}, {"Vibration and touch", "Vibrazione e tocco"}, {"Saves", "Salvataggi"}, {"Performance", "Prestazioni"}, {"Picture", "Immagine"}, {"Suit and weapons", "Nanotuta e armi"}, {"Silent kill", "Uccisione silenziosa"}, {"On the screen", "Sullo schermo"}, {"Keys and hints", "Tasti e suggerimenti"},
        {"Pad sensitivity", "Sensibilit\xc3\xa0 pad"}, {"Look sensitivity", "Sensibilit\xc3\xa0 visuale"}, {"Aim sensitivity", "Sensibilit\xc3\xa0 in mira"}, {"Rumble", "Vibrazione"},
        {"Show FPS", "Mostra FPS, watt, temp. batteria"}, {"Super resolution", "Super risoluzione"}, {"Fill screen", "Riempi schermo"}, {"Sharpness", "Nitidezza"}, {"Screen shape (restart)", "Formato schermo (riavvio)"}, {"Automatic", "Automatico"},
        {"Mode", "Modalit\xc3\xa0"}, {"Export save", "Esporta salvataggio"}, {"Import save", "Importa salvataggio"}, {"Face buttons", "Tasti del controller"},
        {"Frame generation", "Generazione fotogrammi"}, {"Target FPS", "FPS obiettivo"}, {"Audio output", "Uscita audio"}, {"Stick area", "Area degli stick"},
        {"FPS row", "Riga FPS"}, {"SOC row", "Riga temperatura"}, {"BAT row", "Riga batteria e watt"}, {"Driver row", "Riga driver"}, {"Graph row", "Grafico dei tempi"},
        {"Position", "Posizione"}, {"Colour", "Colore"}, {"Outline", "Contorno"}, {"Size", "Grandezza"}, {"Resume", "Riprendi"}, {"Exit game", "Esci"},
        {"Exit game?", "Uscire dal gioco?"}, {"Bow: quick arrow choice", "Arco: scelta rapida frecce"}, {"Original (2 m, 140)", "Originale (2 m, 140)"}, {"Easy (3 m, 240)", "Facile (3 m, 240)"}, {"Very easy (3 m, 360)", "Molto facile (3 m, 360)"}, {"Silent kill difficulty (restart)", "Difficolt\xc3\xa0 (riavvio)"}, {"Hand pop-up", "Mano a comparsa"}, {"Original (off)", "Originale (no)"}, {"Vehicle pad", "Pad del veicolo"}, {"Written hints (restart)", "Suggerimenti scritti (riavvio)"}, {"Original (restart)", "Originale (riavvio)"}, {"Silent kill button", "Tasto"}, {"Melee key", "Tasto pugno"}, {"Original (melee key)", "Originale (tasto pugno)"}, {"Hand", "Mano"}, {"Profile", "Profilo FPS"}, {"Profile (restart)", "Profilo FPS (al riavvio)"}, {"GPU turbo", "GPU turbo"}, {"Dynamic resolution", "Risoluzione dinamica"}, {"Language", "Lingua"}, {"Touch feedback", "Feedback tattile"}, {"Fixed (beta)", "Fisso (beta)"}, {"Circle (beta)", "Cerchio (beta)"}, {"Key (beta)", "Tasto (beta)"}, {"Off", "No"}, {"Light", "Leggero"}, {"Medium", "Medio"}, {"Strong", "Forte"}, {"Background pipelines", "Pipeline in sottofondo"}, {"Keep the draw order", "Ordine dei disegni"}, {"Fix NaN pixels (restart)", "Correggi pixel NaN (riavvio)"}, {"Per-queue NVN state (restart)", "Stato per coda NVN (riavvio)"}, {"Automatic armour", "Armatura automatica"}, {"Aim: lock with a tap", "Mira: blocca con un tocco"}, {"Bow: aim off after the shot", "Arco: togli mira dopo il tiro"}, {"Slow motion in the weapon menu", "Rallentatore nel menu armi"}, {"Action swipe", "Swipe delle azioni"}, {"Outline on the pressed button", "Contorno sul tasto premuto"}, {"Use button", "Tasto USA"}, {"One hand for every action (beta)", "Una mano per ogni azione (beta)"}, {"Minimap size", "Dimensione mappa"}, {"Minimap place", "Posizione mappa"}, {"Minimap place (beta)", "Posizione mappa (beta)"}, {"Action cross", "Attiva croce"}, {"Jump / crouch", "Salto/abbassati"}, {"Icons (restart)", "Icone (riavvio)"}, {"Direct look (beta)", "Visuale diretta (beta)"}, {"Kill distance (restart)", "Distanza (riavvio)"}, {"Kill angle (restart)", "Angolo (riavvio)"}, {"Original ammo (restart)", "Munizioni orig. (riavvio)"}, {"Colour", "Colorate"}, {"Green", "Verdi"}, {"One key: arrows", "Un tasto: frecce"}, {"One key: swipe", "Un tasto: scorri"}, {"Two keys", "Due tasti"}, {"Swipe", "Scorri"}, {"Cross", "Croce"}, {"Wheel", "Ruota"}, {"Centre HUD", "HUD centrale"}, {"Flat", "Piatto"}, {"Arcs", "Semicerchi"}, {"Off", "Spento"}, {"Top tab", "Scheda in alto"}, {"Gear", "Ingranaggio"}, {"Ammo in the centre", "Munizioni al centro"}, {"Physical controller", "Controller fisico"}, {"Cloak key", "Tasto invisibilit\xc3\xa0"}, {"Top HUD", "HUD in alto"}, {"Tab", "Scheda"}, {"Bars", "Barre"}, {"Bars + health", "Barre + salute"}, {"Bars + health (beta)", "Barre + salute (beta)"}, {"Arcs (beta)", "Semicerchi (beta)"}, {"Cross (beta)", "Croce (beta)"}, {"Automatic (beta)", "Automatico (beta)"}, {"Eye", "Occhio"}, {"Circle", "Cerchio"}, {"Classic", "Classica"}, {"Automatic", "Automatico"}, {"Yes", "S\xc3\xac"}, {"No", "No"}, {"Visor", "Visore"}, {"Cloak", "Invisibilità"}, {"None", "Nessuno"}, {"High", "Alta"}, {"Middle", "Media"}, {"Low", "Bassa"}, {"Original", "Originale"}, {"Pop-up", "A comparsa"}, {"Fixed", "Fisso"}, {"Circle", "Cerchio"}, {"Key", "Tasto"}, {"Show FPS, watts, battery temp.", "Mostra FPS, watt, temp. batteria"},
        {"Motion aiming", "Giroscopio"}, {"Edit", "Apri editor"}, {"Export", "Esporta"}, {"Import", "Importa"}, {"Select", "Scegli"},
        {"Docked", "Dock"}, {"Handheld", "Portatile"}, {"Label", "Scritta"}, {"No limit", "Senza limite"}, {"Half", "Met\xc3\xa0 schermo"}, {"Circle", "Cerchio"},
        {"ON", "ON"}, {"OFF", "OFF"}, {"Back", "Indietro"}, {"Cancel", "Annulla"}, {"Reset", "Ripristina"}, {"Save", "Salva"}, {"Hide", "Nascondi"}, {"Show", "Mostra"},
        {"Discard", "Scarta"}, {"Discard your changes?", "Scartare le modifiche?"}, {"Keep editing", "Continua a modificare"},
        {"Cross: On", "Croce: S\xc3\xac"}, {"Cross: Off", "Croce: No"}, {"Drag to move, pinch to resize", "Trascina per spostare, pizzica per ridimensionare"}, {"Snap to grid: Off", "Griglia: spenta"}, {"Snap to grid: On", "Griglia: accesa"},
        {"Unavailable", "Non disponibile"}, {"Failed", "Non riuscito"}, {"Exporting...", "Esporto..."}, {"No save yet", "Nessun salvataggio"},
        {"Import a save", "Importa un salvataggio"}, {"Import this save?", "Importare questo salvataggio?"}, {"Import and close", "Importa e chiudi"},
        {"Game pad", "Pad di gioco"}, {"Menu pad", "Pad dei menu"}, {"Weapon menu pad", "Pad del menu armi"}, {"Suit menu pad", "Pad del menu tuta"}, {"Undo", "Annulla"}, {"Exit", "Esci"},
        {"All keys", "Tutti i tasti"}, {"Grid: On", "Griglia: S\xc3\xac"}, {"Grid: Off", "Griglia: No"},
        {"Fire", "Spara"}, {"Aim", "Mira"}, {"Jump", "Salta"}, {"Crouch", "Abbassati"}, {"Use / reload", "Usa / ricarica"}, {"Change weapon", "Cambia arma"}, {"Armour", "Armatura"},
        {"Run", "Corri"}, {"Melee", "Corpo a corpo"}, {"Binoculars", "Binocolo"}, {"Bow", "Arco"}, {"Fire mode", "Modo di fuoco"}, {"Explosives", "Esplosivi"}, {"Grenade", "Granata"},
        {"Night vision", "Nanovisione"}, {"Weapon menu", "Menu arma"}, {"Use hand", "Mano USA"}, {"Suit menu", "Menu tuta"}, {"Pause", "Pausa"},
        {"Left stick", "Stick sinistro"}, {"Right stick", "Stick destro"}, {"D-pad", "Croce"}, {"Menu button", "Tasto menu"},
    };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) { const char *a = T[i][0], *b = en; while (*a && *a == *b) a++, b++; if (!*a && !*b) return T[i][1]; }
    return en;
}
#define TR(en, zh) (dm_ui_zh() ? (zh) : dm_ui_it() ? tr_it(en) : (en))
enum { OV_STICK_L, OV_STICK_R, OV_BUTTON, OV_DPAD, OV_MENU };   // OV_MENU: the menu button (shown with the gamepad on or off, 70%; env.txt DM_MENU_BUTTON=0 leaves it out): pauses the game and opens the settings
typedef struct { int kind; float ax, x, y, w, h; uint64_t btn; const char *label, *name; } ov_ctl;   // ax: the anchor, as a fraction of the window's width; name: the table's
// The layouts: dm/android/overlay_default.tsv with the game profile's moves (android.tsv overlay rows), compiled by build.py into android_profile.h. Both list the
// same controls in the same order, so a control's index means the same in either (a press keeps it across a change of layout)
#include "android_profile.h"
static const ov_ctl OV_LAYOUTS[2][DM_AOV_N] = {{DM_AOV_TABLET}, {DM_AOV_PHONE}};
#define OV_N DM_AOV_N
// Touch sticks start at the finger's down point; the right stick has finer low-speed aiming.
static inline void ov_touch_stick(float x, float y, float radius, int right, float *dx, float *dy) {
    if (radius <= 0) { *dx = *dy = 0; return; }
    float m = hypotf(x, y) / radius;
    if (m <= 0.05f) { *dx = *dy = 0; return; }
    float v = fminf((m - 0.05f) / 0.95f, 1.0f);
    if (right) v *= 0.7f + 0.3f * v;
    *dx = x / (m * radius) * v; *dy = y / (m * radius) * v;
}
// the layout in use: the phone's when the window is at least OV_PHONE_ASPECT wide for its height (a 20:9 phone is 2.2, a 16:10 tablet 1.6), else the tablet's
#define OV_PHONE_ASPECT 1.9f
// DM_OVERLAY_SPLIT=1 (start-up, off by default): a window narrower than 3:2 (an unfolded Galaxy Z Fold: 2184 x 1968; a 4:3 tablet; a split-screen window) can put the
// picture across its top, as wide as the window, and the gamepad in the band left under it, instead of over a picture letterboxed in the middle: the band is
// laid out as a window of its own (a 2184 x 740 band takes the phone's layout). gfx_vk_present.c places the picture to match while the gamepad shows, and the
// player's own positions (the layout editor, the menu button's drag) are kept against the band (ov_drag_place). A band under a quarter of the height is not used
#define OV_SPLIT_ASPECT 1.5f
// the band is used only where its face buttons can be at least this wide. Players found the unfolded Galaxy Z Fold7's 8.7 mm comfortable. A 4:3 tablet's
// 384-pixel band gives 6.2 mm and an older Z Fold 6.7 mm: those keep the gamepad over the picture. A window taller than wide takes the band whatever the size:
// there the sides of the gamepad over the picture meet in the middle (half of a Legion Y700 in split screen: the right stick over the d-pad), and its band gives 7.0 mm
#define OV_BAND_MIN_MM 8.0f
static inline int ov_split_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_OVERLAY_SPLIT"); on = e && atoi(e) > 0; } return on; }
int dm_external_active(void);   // (front_android.c) the picture is on an external display: the phone's window is all gamepad, with no picture to leave room for
int dm_overlay_dpi(void);   // the display's density, 0 = unknown
static inline float ov_band_face_mm(float W, float bandh, int dpi);
static inline int ov_band(float W, float H, float *y0, float *bh) {   // the band's top and height, for a W x H window; 0: no band
    if (!ov_split_on() || dm_external_active() || W <= 0 || H <= 0 || W / H >= OV_SPLIT_ASPECT) return 0;
    float ph = W * 9.0f / 16.0f, bandh = H - ph; if (bandh < 0.25f * H) return 0;   // (a 16:9 picture: every Switch game's)
    int dpi = dm_overlay_dpi(); if (W >= H && dpi > 0 && dpi < 0xfffe && ov_band_face_mm(W, bandh, dpi) < OV_BAND_MIN_MM) return 0;
    *y0 = ph; *bh = bandh; return 1;
}
static inline int ov_layout_for_size(int width, int height) {
    float y0, bh, h = (float)height; if (ov_band((float)width, h, &y0, &bh)) h = bh;
    return h > 0 && (float)width / h >= OV_PHONE_ASPECT; }
int dm_overlay_layout(void);   // front_android.c: 0 the tablet's, 1 the phone's
#define OV_CTLS (OV_LAYOUTS[dm_overlay_layout()])
#define OV_KNOB 0.42f        // a stick's knob radius, of the stick's (the theme-less drawing)
#define OV_MENU_ALPHA 0.70f
#define OV_FLASH_NS 180000000ll   // a pressed button's flash fades to its held glow in this time
// front_android.c → gfx_vk_present.c: what to draw (0 nothing; 1 the gamepad; 2 only the menu button). Show gamepad decides between 1 and 2 even with a
// controller attached. Where a stick's knob is (its offset from the stick's centre
// in stick radii, -1..1), and when each control was pressed (0 = not held; for the d-pad, its four directions by DM_BTN_* bit; a stick: while a finger holds it)
int dm_overlay_visible(void);
void dm_overlay_knob(int stick, float *dx, float *dy);
// Stick area (the pause menu's Gamepad tab, settings.txt stick_zone=; issue #589): 0 a stick takes the touches on and around its circle; 1 half screen: a touch
// that goes down on no control in the left half of the gamepad's window is the left stick's, in the right half the right stick's, centred where it went down
// (as a touch on the circle is: g_ptr_origin), so no touch of the game's touch screen is left there. dm_overlay_stick_at moves a held stick's centre (b: ov_box,
// on a W x H window) to that point; 0 when the stick is at its place
int dm_overlay_stick_zone(void);
int dm_overlay_stick_at(int stick, float W, float H, float b[4]);
int64_t dm_overlay_pressed(int ctl, uint64_t bit);   // CLOCK_MONOTONIC ns of the press, 0 = not held
// the player's own layout (the layout editor; the menu button can also be dragged any time, where it hides nothing of the game's): a control's centre as
// fractions of the window's width and height and its size factor, per layout, kept in settings.txt. 1 and x, y when the player moved the control, 0 when it
// is where the layout puts it; *s is its size factor either way (1 = the layout's)
int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s);
int dm_overlay_custom_ver(void);   // counts the changes (the theme-less drawing is rasterized again)
// a control the player hid in the layout editor (Hide): not drawn and not touchable in play. In the editor it is drawn and can be chosen, so it can be
// shown again: dm_overlay_hidden says whether it is hidden, dm_overlay_off whether play leaves it out now (hidden and the editor closed). The player never hides the menu button; DM_MENU_BUTTON=0 does (front_android.c g_menu_btn)
int dm_overlay_hidden(int layout, int ctl);
int dm_overlay_off(int layout, int ctl);
static inline int ov_off(const ov_ctl *c);   // (below: c in OV_LAYOUTS)
float dm_overlay_opacity(void);    // the gamepad's opacity, 0.2..0.8 (the menu's Opacity slider)
static inline int ov_index(const ov_ctl *c, int *layout) { int k = (int)(c - &OV_LAYOUTS[0][0]); *layout = k / OV_N; return k % OV_N; }   // c: in OV_LAYOUTS
static inline float ov_cscale(const ov_ctl *c) { int l, i = ov_index(c, &l); float x, y, s = 1; dm_overlay_custom(l, i, &x, &y, &s); return s; }
static inline int ov_off(const ov_ctl *c) { int l, i = ov_index(c, &l); return dm_overlay_off(l, i); }
#define OV_DRAG_SLOP 0.02f   // a press on the menu button that moves this far (of the window's height) drags it instead of opening the menu
// the controls' size factor: 1, or more on a small screen so a face button stays at least OV_MIN_MM wide (sizes follow the window's height, which on a
// 6.7" phone made them 7 mm against 12 on an 8.8" tablet). A side's controls grow out from its bottom corner with their size (ov_box), so they keep their
// spacing; the factor stops where they would leave the window (ov_fit_scale). Grown around their own centres, the Odin 3's x1.45 made eleven pairs overlap
#define OV_MIN_MM 10.0f
float dm_overlay_scale(void);
// the top strip of layout L at scale 1: down to the menu button's bottom edge (the middle's controls), where the frame rate counter's FPS row also sits
// (gfx_vk_present.c ov_fps: to about 0.06 of the height). A side control whose top edge is above it sits beside the menu button (the phone's - and +), the
// others below it. The counter's temperature rows are not part of the strip: with them the counter reaches 0.09 (one row) or 0.12 (both) of the height,
// and on the tablet layout a grown - starts under them (the Odin 3 at x1.20: - from 0.079, so the rows cover its top; the counter takes no touches).
// Keeping all three rows clear would hold the Odin 3 at about x1.12, smaller controls for every player for a diagnostic few turn on
static inline float ov_strip(const ov_ctl *L) { float top = 0; for (int i = 0; i < OV_N; i++) if (L[i].ax == 0.5f) top = fmaxf(top, L[i].y + L[i].h / 2); return top; }
static inline int ov_beside(const ov_ctl *L, const ov_ctl *c) { return c->ax != 0.5f && c->y - c->h / 2 < ov_strip(L); }
// where a control is now, in window pixels: its centre x, y and half its width and height. A side's control (anchored to the left or the right edge) is
// x window heights from its edge and 1 - y up from the bottom at scale 1; at scale s both distances are s times as far, so the whole side scales about
// its bottom corner. The menu button (anchored to the middle) stays at the top middle, growing down from the top edge, and so do the controls beside it
// (ov_beside: they scale about their side's top corner, y down from the top edge)
static inline void ov_box(const ov_ctl *c, float W, float H, float b[4]) {   // (c: in OV_LAYOUTS, whose index finds the player's own place and size)
    float y0 = 0, bh; if (ov_band(W, H, &y0, &bh)) H = bh;   // (ov_band: the band under the picture is the gamepad's window)
    int l, i = ov_index(c, &l); float s = dm_overlay_scale(), mx, my, cs = 1;
    if (dm_overlay_custom(l, i, &mx, &my, &cs)) { b[0] = mx * W; b[1] = my * H; }
    else if (c->ax == 0.5f) { b[0] = c->ax * W + c->x * H; b[1] = c->y * H * s; }
    else if (ov_beside(OV_LAYOUTS[l], c)) { b[0] = c->ax * W + c->x * H * s; b[1] = c->y * H * s; }
    else { b[0] = c->ax * W + c->x * H * s; b[1] = H - (1 - c->y) * H * s; }
    b[2] = c->w * H * s * cs / 2; b[3] = c->h * H * s * cs / 2; b[1] += y0;
}
// the largest scale up to s (and at least 1) at which the side controls of layout L, grown as ov_box places them, stay on a W x H window and apart:
// - a control below the top strip stays inside its half of the width (the two sides never meet) and below the strip, which reaches down to the menu
//   button's bottom edge and the bottom edges of the controls beside it, grown as they grow (on the Odin 3, x1.30 put - under the counter's FPS row in the top left)
// - a control beside the strip (the phone's - and +) stays clear of the menu button and on the screen; growing out from its side's top corner, it only
//   moves away from that corner, so the frame rate counter there that it clears at x1 it clears at any scale
static inline float ov_fit_scale(const ov_ctl *L, float W, float H, float s) {
    if (W <= 0 || H <= 0) return s;
    float top = ov_strip(L), strip = top, mid = 0;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i];
        if (c->ax == 0.5f) mid = fmaxf(mid, fabsf(c->x) + c->w / 2);
        else if (c->y - c->h / 2 < top) strip = fmaxf(strip, c->y + c->h / 2);
    }
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (c->ax == 0.5f) continue;
        float out = fabsf(c->x) + c->w / 2;
        if (c->y - c->h / 2 < top) {
            if (c->y + c->h / 2 > 0) s = fminf(s, 1 / (c->y + c->h / 2));
            if (out + mid > 0) s = fminf(s, W / H / 2 / (out + mid));
        } else {
            float up = 1 - c->y + c->h / 2;
            if (up + strip > 0) s = fminf(s, 1 / (up + strip));
            if (out > 0) s = fminf(s, W / H / 2 / out);
        }
    }
    return fmaxf(s, 1);
}
static inline float ov_band_face_mm(float W, float bandh, int dpi) {
    float face = 0.1f; const ov_ctl *L = OV_LAYOUTS[W / bandh >= OV_PHONE_ASPECT]; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_A) face = L[i].w;
    float mm = face * bandh / (float)dpi * 25.4f, s = OV_MIN_MM / mm; if (s < 1) s = 1; if (s > 1.45f) s = 1.45f;
    return mm * ov_fit_scale(L, W, bandh, s);
}
// a dragged control's centre on one axis (half: its half size, extent: the window's): kept on the screen, and with step > 0 on the nearest multiple
// of step that keeps it there (none may fit an oversized control)
static inline float ov_drag_pos(float p, float half, float extent, float step) {
    float lo = fminf(half, extent / 2), hi = extent - lo;
    if (step > 0) {
        float first = ceilf(lo / step), last = floorf(hi / step);
        if (first <= last) return fminf(fmaxf(roundf(p / step), first), last) * step;
    }
    return fminf(fmaxf(p, lo), hi);
}
// where a control dragged to (x, y) on a W x H window is kept: its centre as fractions of the window's width and of the gamepad's height, as ov_box reads
// them back (with a band under the picture, of the band and from its top, and kept inside it). steps: the grid rows over that height (0: none)
static inline void ov_drag_place(float x, float y, float hw, float hh, float W, float H, int steps, float *fx, float *fy) {
    float y0 = 0, bh = H; ov_band(W, H, &y0, &bh);
    float step = steps > 0 ? bh / (float)steps : 0;
    *fx = ov_drag_pos(x, hw, W, step) / W; *fy = ov_drag_pos(y - y0, hh, bh, step) / bh;
}
// its corners' radius: a round control (as wide as high), the menu button (a pill) and the d-pad (its diagonals) are round; the shoulder buttons are rounded boxes
static inline float ov_corner(const ov_ctl *c, const float b[4]) { float m = fminf(b[2], b[3]); return c->w == c->h || c->kind == OV_MENU ? m : m * 0.35f; }
// the signed distance from (dx, dy), an offset from a rounded box's centre, to its edge (negative inside); hw, hh: half its width and height, rad: its corners
static inline float ov_box_sdf(float dx, float dy, float hw, float hh, float rad) {
    float qx = fabsf(dx) - hw + rad, qy = fabsf(dy) - hh + rad, px = qx > 0 ? qx : 0, py = qy > 0 ? qy : 0;
    return sqrtf(px * px + py * py) + fminf(fmaxf(qx, qy), 0) - rad;
}
// the same for a control (b: ov_box), (dx, dy) in pixels from its centre
// patch-c3tondi (NxBridge): i tasti non quadrati (L, R, ZL, ZR) diventano tondi: un cerchio largo quanto il lato corto, al centro del tasto (prima: un rettangolo arrotondato)
static inline float ov_sdf(const ov_ctl *c, const float b[4], float dx, float dy) {
    if (c->kind == OV_BUTTON && c->w != c->h) return hypotf(dx, dy) - fminf(b[2], b[3]);
    return ov_box_sdf(dx, dy, b[2], b[3], ov_corner(c, b)); }
#define OV_REACH_MIN 0.045f   // a small button (-, +, the menu button) still takes touches this far from its centre (of the window's height)
// how far outside its edge a control still takes a touch, in pixels: a button a quarter of its size (at least to OV_REACH_MIN), a stick or the d-pad half
static inline float ov_reach(const ov_ctl *c, const float b[4], float H) {
    float m = fminf(b[2], b[3]);
    return c->kind == OV_BUTTON || c->kind == OV_MENU ? fmaxf(m * 0.10f, OV_REACH_MIN * H * dm_overlay_scale() - m) : m * 0.5f;   // (patch-c3tondi: margine dei tasti 0.25 -> 0.10)
}
// A small area between adjacent face buttons lets one thumb press both without changing their individual hit areas.
int dm_is_c3(void);
static inline uint64_t ov_face_combo(const ov_ctl *layout, float x, float y, float W, float H) {
    if (dm_is_c3()) return 0;   // Crysis 3 has no use for two face keys in one touch: in its menus a touch between A and B confirmed and went back together
    const uint64_t face = DM_BTN_A | DM_BTN_B | DM_BTN_X | DM_BTN_Y;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *a = &layout[i]; if (a->kind != OV_BUTTON || !(a->btn & face) || ov_off(a)) continue;
        for (int j = i + 1; j < OV_N; j++) {
            const ov_ctl *b = &layout[j]; uint64_t pair = a->btn | b->btn;
            if (b->kind != OV_BUTTON || !(b->btn & face) || ov_off(b) || a->btn == b->btn || pair == (DM_BTN_A | DM_BTN_Y) || pair == (DM_BTN_X | DM_BTN_B)) continue;
            float ab[4], bb[4]; ov_box(a, W, H, ab); ov_box(b, W, H, bb);
            float distance = hypotf(ab[0] - bb[0], ab[1] - bb[1]);
            float radius = fminf(fminf(ab[2], ab[3]), fminf(bb[2], bb[3]));
            if (distance < radius || distance > radius * 3.5f) continue;
            if (hypotf(x - (ab[0] + bb[0]) * 0.5f, y - (ab[1] + bb[1]) * 0.5f) <= radius * 0.35f) return pair;
        }
    }
    return 0;
}
static inline uint64_t ov_button_bits(const ov_ctl *layout, const ov_ctl *button, float x, float y, float W, float H) {
    uint64_t pair = (button->btn & (DM_BTN_A | DM_BTN_B | DM_BTN_X | DM_BTN_Y)) ? ov_face_combo(layout, x, y, W, H) : 0;
    return pair && (pair & button->btn) ? pair : button->btn;
}
// a d-pad direction's circle in the theme-less drawing: centre offset and radius, in the d-pad's half width (k: 0 right, 1 left, 2 down, 3 up)
static inline void ov_dpad_dir(int k, float *ox, float *oy, float *r) { float s = 0.42f; *ox = k == 0 ? s * 1.2f : k == 1 ? -s * 1.2f : 0; *oy = k == 2 ? s * 1.2f : k == 3 ? -s * 1.2f : 0; *r = s * 0.75f; }
static const uint64_t OV_DPAD_BITS[4] = {DM_BTN_RIGHT, DM_BTN_LEFT, DM_BTN_DOWN, DM_BTN_UP};

// ---- the app's theme (overlay_theme.c): the gamepad drawn as its design's sprites, from the APK's assets/overlay (porter packs the game's pack from
// dm/android/themes). A sprite belongs to a control (and, for the d-pad, a direction), is drawn in one of its states, and sits at an offset from the control's
// centre; offsets and sizes are the design's CSS pixels, which the window's height scales (the design's height = the window's) ----
enum { OVT_IDLE, OVT_HELD, OVT_KNOB, OVT_DECOR, OVT_PLAIN, OVT_PLAINH, OVT_RUN };   // (OVT_RUN, patch-c3skin3: the left stick while it runs)   // (OVT_PLAIN / OVT_PLAINH, patch-c3ctx4: a control's plain look on a context's pad, at rest / held)   // a button or a stick's base at rest or held; a stick's knob; a decoration drawn under the controls
typedef struct { int ctl, dir, state; float u, v, w, h, ox, oy; } ov_tsprite;   // dir: OV_DPAD_BITS's index, -1 none; u, v, w, h: in the atlas, texels; ox, oy: top left, CSS px
typedef struct { int layout, w, h; uint8_t *px; float dh, scale, travel, alpha; int n; ov_tsprite *sp; } ov_theme;   // px: w x h RGBA; dh: the design's height;
                                                                                                                       // scale: texels per CSS px; travel: the knob's, CSS px
const ov_theme *dm_overlay_theme(int layout);   // the theme's sprites for a layout, NULL when the app has none (it keeps its pixels until dm_overlay_theme_done)
void dm_overlay_theme_done(const ov_theme *t);   // the pixels are on the GPU: their memory can go

// ---- the frame rate counter's options (settings.txt fps_rows, fps_pos, fps_colour, fps_outline, fps_size), packed in one int for the backend (dm_fps_opts) ----
enum { FPSO_FPS = 1, FPSO_SOC = 2, FPSO_BAT = 4, FPSO_DRV = 8, FPSO_GRAPH = 16, FPSO_ALL = 31, FPSO_ROWS_DEFAULT = FPSO_FPS | FPSO_SOC | FPSO_BAT };   // fps_rows: the rows shown, a bit each (the driver row: the Vulkan driver in use; the graph: the frame times, one bar a frame); by default FPS, SOC and BAT, the counter before these options (the driver row and the graph would make it reach the - button or L and ZL on a 1920x1080 window)
enum { FPSO_TL, FPSO_TR, FPSO_BL, FPSO_BR, FPSO_POS_N };   // fps_pos: the corner (top left, top right, bottom left, bottom right)
enum { FPSO_WHITE, FPSO_YELLOW, FPSO_GREEN, FPSO_CYAN, FPSO_MAGENTA, FPSO_COLOUR_N };   // fps_colour: the text (a temperature too hot stays red)
enum { FPSO_BOX, FPSO_NONE, FPSO_THIN, FPSO_MEDIUM, FPSO_THICK, FPSO_OUTLINE_N };   // fps_outline: the dark block behind the rows; nothing; a black outline round each letter, 1, 2 or 3 font texels
enum { FPSO_SMALL, FPSO_NORMAL, FPSO_LARGE, FPSO_XL, FPSO_SIZE_N };   // fps_size: the letters' scale = base - 1, base, base + 1, 2 * base (base: 2.2% of the window's height / PF_CAP, at least 2)
static const char *const FPSO_POS_NAMES_EN[FPSO_POS_N] = {"Top left", "Top right", "Bottom left", "Bottom right"};
static const char *const FPSO_POS_NAMES_ZH[FPSO_POS_N] = {"左上", "右上", "左下", "右下"};
static const char *const FPSO_POS_NAMES_IT[FPSO_POS_N] = {"In alto a sinistra", "In alto a destra", "In basso a sinistra", "In basso a destra"};
#define FPSO_POS_NAMES (dm_ui_zh() ? FPSO_POS_NAMES_ZH : dm_ui_it() ? FPSO_POS_NAMES_IT : FPSO_POS_NAMES_EN)
static const char *const FPSO_COLOUR_NAMES_EN[FPSO_COLOUR_N] = {"White", "Yellow", "Green", "Cyan", "Magenta"};
static const char *const FPSO_COLOUR_NAMES_ZH[FPSO_COLOUR_N] = {"白色", "黄色", "绿色", "青色", "洋红"};
static const char *const FPSO_COLOUR_NAMES_IT[FPSO_COLOUR_N] = {"Bianco", "Giallo", "Verde", "Ciano", "Magenta"};
#define FPSO_COLOUR_NAMES (dm_ui_zh() ? FPSO_COLOUR_NAMES_ZH : dm_ui_it() ? FPSO_COLOUR_NAMES_IT : FPSO_COLOUR_NAMES_EN)
static const char *const FPSO_OUTLINE_NAMES_EN[FPSO_OUTLINE_N] = {"Box", "None", "Thin", "Medium", "Thick"};
static const char *const FPSO_OUTLINE_NAMES_ZH[FPSO_OUTLINE_N] = {"黑底", "无", "细边", "中边", "粗边"};
static const char *const FPSO_OUTLINE_NAMES_IT[FPSO_OUTLINE_N] = {"Riquadro", "Niente", "Sottile", "Medio", "Spesso"};
#define FPSO_OUTLINE_NAMES (dm_ui_zh() ? FPSO_OUTLINE_NAMES_ZH : dm_ui_it() ? FPSO_OUTLINE_NAMES_IT : FPSO_OUTLINE_NAMES_EN)
static const char *const FPSO_SIZE_NAMES_EN[FPSO_SIZE_N] = {"Small", "Normal", "Large", "Extra large"};
static const char *const FPSO_SIZE_NAMES_ZH[FPSO_SIZE_N] = {"小", "标准", "大", "特大"};
static const char *const FPSO_SIZE_NAMES_IT[FPSO_SIZE_N] = {"Piccolo", "Normale", "Grande", "Molto grande"};
#define FPSO_SIZE_NAMES (dm_ui_zh() ? FPSO_SIZE_NAMES_ZH : dm_ui_it() ? FPSO_SIZE_NAMES_IT : FPSO_SIZE_NAMES_EN)
static const uint8_t FPSO_RGB[FPSO_COLOUR_N][3] = {{255, 255, 255}, {255, 220, 0}, {64, 255, 96}, {0, 230, 255}, {255, 64, 255}};
#define FPSO_DEFAULT (FPSO_ROWS_DEFAULT | FPSO_TL << 5 | FPSO_WHITE << 7 | FPSO_BOX << 10 | FPSO_NORMAL << 13)
static inline int fpso_rows(int o) { return o & 31; }
static inline int fpso_pos(int o) { return o >> 5 & 3; }
static inline int fpso_colour(int o) { return o >> 7 & 7; }
static inline int fpso_outline(int o) { return o >> 10 & 7; }
static inline int fpso_size(int o) { return o >> 13 & 3; }
static inline int fpso_pack(int rows, int pos, int colour, int outline, int size) { return rows | pos << 5 | colour << 7 | outline << 10 | size << 13; }
static inline int fpso_scale(int base, int size) { return size == FPSO_SMALL ? (base > 1 ? base - 1 : 1) : size == FPSO_LARGE ? base + 1 : size == FPSO_XL ? 2 * base : base; }
// ---- the pause menu: a panel in the middle of the window: a row of tabs, the open tab's rows, and Resume. Everything is placed in a panel rectangle p
// (x, y, width, height: the window's for touches, the raster's for drawing), so the touches and the drawing agree ----
enum { OVM_OVERLAY, OVM_OPACITY, OVM_EDIT, OVM_RUMBLE, OVM_FPS, OVM_SR, OVM_STRETCH, OVM_SHARP, OVM_MODE, OVM_EXPORT, OVM_IMPORT, OVM_PAD, OVM_AUDIO,
       OVM_PIN, OVM_OC, OVM_FRAMEGEN, OVM_FG_TARGET, OVM_FG_IMPORT, OVM_MOTION,
       OVM_ROW_FPS, OVM_ROW_SOC, OVM_ROW_BAT, OVM_ROW_DRV, OVM_ROW_GRAPH, OVM_POS, OVM_COLOUR, OVM_OUTLINE, OVM_SIZE, OVM_ZONE, OVM_DYN, OVM_LANG, OVM_C3_AA, OVM_C3_ZL, OVM_C3_BOW, OVM_C3_SLOW, OVM_C3_SWIPE, OVM_C3_RING, OVM_C3_USE, OVM_C3_HAND, OVM_C3_HUDSZ, OVM_C3_HUDPOS, OVM_T_ASYNC, OVM_T_ORDER, OVM_T_NAN, OVM_T_QVP, OVM_HAPT, OVM_C3_ACT, OVM_C3_HSTYLE, OVM_C3_TABST, OVM_C3_AMMO, OVM_C3_CTL, OVM_C3_CLOAKST, OVM_C3_JCS, OVM_C3_ICO, OVM_C3_HUDO, OVM_C3_DLOOK, OVM_C3_KD, OVM_C3_KA, OVM_C3_HINTS, OVM_C3_SKP, OVM_C3_RUN, OVM_C3_SENS, OVM_C3_SENSA, OVM_C3_SENSG, OVM_C3_SENSGA, OVM_C3_ARR, OVM_C3_SHAPE, OVM_RESUME, OVM_EXIT, OVM_TAB, OVM_N };   // OVM_TAB: the tabs' row;
            // OVM_EXIT: the bottom row's Exit game half — the row keeps OVM_RESUME as its item, the draw and menu_touch split it at one midline
            // OVM_PIN: the frame-rate pin, one value on with each press (follow, 60, 40, 30 — DM_FPS_PIN, live: the governor re-reads it every 30 frames);
            // OVM_OC: the GPU's turbo clock, on or off (DM_GPU_TURBO, live); neither has a bit of its own in dm_menu_state — a press bumps the change toggle (bit 30), as the stick area's row does
            // (the game's frame-rate limit, DM_FPS_TARGET, is the game page's "Frame rate limit" row: it is read once at the game's start, so it is a run-up setting, not a menu row)
            // OVM_MOTION: the device's gyroscope moves player 1's six-axis sensor (DM_MOTION, live; front_android.c motion_set) — Android only, the Linux front has no sensors
            // OVM_FRAMEGEN, OVM_FG_TARGET, OVM_FG_IMPORT: the Android frame-generation switch, target and DLL import (not listed in the Linux tab table)
            // OVM_ZONE: the sticks' touch area, their circles or half the screen each (dm_overlay_stick_zone);
            // OVM_ROW_*: the counter's rows on or off; OVM_POS .. OVM_SIZE: its corner, colour, outline and size, one value on with each press (fpso_step below);
            // OVM_EDIT: the layout editor; OVM_MODE: handheld (performance) or docked (resolution); OVM_EXPORT, OVM_IMPORT: the save manager (saves_android.c);
            // OVM_SR: Super resolution (the present pass upscales the game's picture into a larger window); OVM_SHARP: its Sharpness slider (0 to 100 percent by 25);
            // OVM_STRETCH: Fill screen — the present stretches the picture over the whole window, aspect ignored (dm_overlay_stretch, settings.txt stretch=);
            // OVM_PAD: a controller's face buttons by their position or by their label (front_android.c pad_labels)
#ifdef DM_LINUX
#define OVM_TABS 5   // (ov_menu_item takes the tab modulo it)
static inline int ovm_tabs(void) { return OVM_TABS; }
#else
#define OVM_TABS 4   // nx2arm-c3: Gioco, Grafica, Crysis, HUD (the Tests tab is gone: the settings.txt tst_ rows still apply)
int dm_is_c3(void);   // c3_game.c
int dm_menu_pad(void) __attribute__((weak)), dm_menu_pad_row(int item) __attribute__((weak));   // (c3pad1) front_android.c: a controller plays Crysis 3; the row shown for the table's, -1 none
static inline int ovm_tabs(void) { return dm_is_c3() ? OVM_TABS - 2 * (dm_menu_pad && dm_menu_pad()) : 2; }   // (2026-12-18) the CRYSIS and HUD tabs in Crysis 3's runtime only
#endif
#ifdef DM_LINUX
#define OVM_PER_TAB 12
#else
#define OVM_PER_TAB 14
#endif
// (a tab's rows: as many for every tab, the panel keeps its size; Audio output sits with the gamepad's settings)
#ifdef DM_LINUX
// The Linux front (front_linux.c): the touch gamepad's own rows (shown, opacity, the layout editor, the
// sticks' touch area), the save manager and the audio picker are the app's — not listed here; a physical
// controller's rumble and face-button mapping are the Gamepad tab's rows. Five tabs, the same names as the
// app's; Exit game sits on the bottom row's left half, as on Android (dm_menu_quit ends the process the
// way the window's close does, so the launcher's window comes back). Frame generation is Android-only.
// The Game tab's mode row rides the shared dm_opmode / dm_set_opmode (hle_oe.c), persisted as docked=;
// the Counter tab's SOC / BAT rows read the kernel's thermal zones and the battery's power_supply sysfs
// (dm_counter_temps, front_linux.c) — a machine without them simply draws neither row.
static const int OVM_TAB_ITEMS[OVM_TABS][OVM_PER_TAB] = {{OVM_RUMBLE, OVM_PAD, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
                                                          {OVM_FPS, OVM_MODE, OVM_OC, -1, -1, -1, -1, -1, -1, -1, -1, -1},
                                                          {OVM_SR, OVM_STRETCH, OVM_SHARP, -1, -1, -1, -1, -1, -1, -1, -1, -1},
                                                          {OVM_ROW_FPS, OVM_ROW_SOC, OVM_ROW_BAT, OVM_ROW_DRV, OVM_ROW_GRAPH, -1, -1, -1, -1, -1, -1, -1},
                                                          {OVM_POS, OVM_COLOUR, OVM_OUTLINE, OVM_SIZE, -1, -1, -1, -1, -1, -1, -1, -1}};
static const char *const OVM_TAB_NAMES_EN[OVM_TABS] = {"Gamepad", "Game", "Picture", "Counter", "Style"};
static const char *const OVM_TAB_NAMES_ZH[OVM_TABS] = {"手柄", "游戏", "画面", "计数", "样式"};
#else
// nx2arm-c3: four tabs. Gioco: what a player touches while playing (the gamepad, the counter, the gyroscope, rumble, saves, audio);
// Grafica: the picture and the frame rate; Crysis: the game's own switches (patch-c3 series, next step); Prove: the technical rows
// (the approved mock-up, crysis2/layout/menu_*.png: only these rows; the rest of nx2Arm's rows are gone from the menu, their settings stay as they are)
static const int OVM_TAB_ITEMS[OVM_TABS][OVM_PER_TAB] = {{OVM_PAD, OVM_EDIT, OVM_OPACITY, OVM_C3_RUN, OVM_C3_SENS, OVM_C3_SENSA, OVM_MOTION, OVM_C3_SENSG, OVM_C3_SENSGA, OVM_RUMBLE, OVM_HAPT, OVM_EXPORT, OVM_IMPORT, OVM_LANG},   // (c3ctlauto1) no Physical controller row: it works by itself
                                                           // (c3menu5) the full rows are back for testing (the beta short list hid them); the action swipe row stays removed
                                                         {OVM_FPS, OVM_PIN, OVM_DYN, OVM_OC, OVM_MODE, OVM_SR, OVM_SHARP, OVM_C3_SHAPE, -1, -1, -1, -1, -1, -1},
                                                         {OVM_C3_ZL, OVM_C3_BOW, OVM_C3_ARR, OVM_C3_AA, OVM_C3_SLOW, OVM_C3_SKP, OVM_C3_KD, -1, -1, -1, -1, -1, -1, -1},
                                                         {OVM_C3_HSTYLE, OVM_C3_HUDPOS, OVM_C3_ACT, OVM_C3_USE, OVM_C3_HINTS, -1, -1, -1, -1, -1, -1, -1, -1, -1}};
// nx2arm-c3: the Tests tab's rows: the env.txt switches of the graphics fixes, kept in settings.txt tst_<name>= (they win over env.txt at the next start);
// the background pipelines and the draw order act at once, the NaN fix and the per-queue state at the next start
static const char *const OVM_T_ENV[4] = {"DM_VK_ASYNC_PIPE", "DM_VK_ORDER_KEEP", "DM_VK_NAN_SANITIZE", "DM_C3_QVP"};
static const int OVM_T_DEF[4] = {1, 0, 0, 1};   // (unset: the runtime's own default)
// nx2arm-c3: the Crysis tab's switches, one bit each of front_android.c dm_c3_sw (live; settings.txt c3sw=)
enum { C3SW_ARMOUR, C3SW_ZL, C3SW_BOW, C3SW_SLOW, C3SW_SWIPE, C3SW_RING, C3SW_USEFIX, C3SW_USERING, C3SW_USEKEY, C3SW_HAND, C3SW_JCOFF, C3SW_JCTS, C3SW_DLOOK, C3SW_N };   // C3SW_JCOFF (c3jcs1): the jump key's swipe off (set: a plain jump key and the crouch key apart; clear = swipe on, the default); C3SW_JCTS (c3jcs2): the swipe on with the old TAP / SWIPE look
//   // C3SW_HAND (beta): one hand for every action (the pop-up and the prompts: pick up, grab, silent kill; not the padlock)
//   // C3SW_USEKEY (with USEFIX): a plain key with USE on it that blinks red   // C3SW_USERING (with USEFIX): the fixed USE button as an empty white circle that fills   // C3SW_USEFIX: the USE hand fixed on screen (fills when there is something to use) instead of the pop-up
int dm_c3_sw(int bit);
static const char *const OVM_TAB_NAMES_EN[OVM_TABS] = {"GAME", "GRAPHICS", "ASSIST", "HUD"};
static const char *const OVM_TAB_NAMES_ZH[OVM_TABS] = {"游戏", "画面", "Crysis", "HUD"};
static const char *const OVM_TAB_NAMES_IT[OVM_TABS] = {"GIOCO", "GRAFICA", "AIUTI", "HUD"};
#endif
#ifdef DM_LINUX
#define OVM_TAB_NAMES (dm_ui_zh() ? OVM_TAB_NAMES_ZH : OVM_TAB_NAMES_EN)
#else
#define OVM_TAB_NAMES (dm_ui_zh() ? OVM_TAB_NAMES_ZH : dm_ui_it() ? OVM_TAB_NAMES_IT : OVM_TAB_NAMES_EN)
#endif
#define OVM_ROWS (OVM_PER_TAB + 2)   // logical row capacity: tabs, body actions, Resume
#define OVM_VISIBLE 6              // fixed-size body viewport; extra items scroll instead of shrinking all text (c3menu10: 6; 7 was hard to read and to touch, with 5 there was too much to scroll)
#define OVM_VIEW_ROWS (OVM_VISIBLE + 2)
#define OVM_SCROLL_UNITS 1024      // fixed-point rows for continuous dragging, with no row snapping
int dm_menu_scroll_position(void);
int dm_menu_exit_armed(void);   // Exit game armed (one press on the bottom row's left half; the next press on it ends the game — front_android.c menu_do)
static inline float ov_menu_scroll_rows(int position) { return (float)position / OVM_SCROLL_UNITS; }
static inline uint64_t ov_menu_raster_key(int state, int position) { return state < 0 ? UINT64_MAX : (uint64_t)(uint32_t)state << 32 | (uint32_t)position; }
static inline int fpso_step(int o, int item) {   // the options after a press on a menu item: a row's bit flips, the others go to their next value (and round)
    int r = fpso_rows(o), p = fpso_pos(o), c = fpso_colour(o), l = fpso_outline(o), z = fpso_size(o);
    switch (item) {
    case OVM_ROW_FPS: r ^= FPSO_FPS; break;
    case OVM_ROW_SOC: r ^= FPSO_SOC; break;
    case OVM_ROW_BAT: r ^= FPSO_BAT; break;
    case OVM_ROW_DRV: r ^= FPSO_DRV; break;
    case OVM_ROW_GRAPH: r ^= FPSO_GRAPH; break;
    case OVM_POS: p = (p + 1) % FPSO_POS_N; break;
    case OVM_COLOUR: c = (c + 1) % FPSO_COLOUR_N; break;
    case OVM_OUTLINE: l = (l + 1) % FPSO_OUTLINE_N; break;
    case OVM_SIZE: z = (z + 1) % FPSO_SIZE_N; break;
    default: break;
    }
    return fpso_pack(r, p, c, l, z);
}
int dm_menu_audio_available(void);
int dm_menu_lossless_import_available(void);
int dm_menu_lang_available(void);   // (c3lang2) the Language row only with italian=1 in settings.txt
static inline int ov_menu_item(int tab, int row) {
    int item = row == 0 ? OVM_TAB : row == OVM_ROWS - 1 ? OVM_RESUME : row > 0 && row < OVM_ROWS - 1 ? OVM_TAB_ITEMS[(tab % ovm_tabs() + ovm_tabs()) % ovm_tabs()][row - 1] : -1;
    if (item == OVM_FG_IMPORT && !dm_menu_lossless_import_available()) return -1;
    if (item == OVM_LANG && !dm_menu_lang_available()) return -1;
#ifndef DM_LINUX
    if (item >= 0 && dm_menu_pad_row) item = dm_menu_pad_row(item);   // (c3pad1)
    if (item < 0) return -1;
#endif
    return item == OVM_AUDIO && !dm_menu_audio_available() ? -1 : item;
}
#define OV_MENU_ROW 0.115f   // row height, of the window's height
#define OV_MENU_W 1.55f      // panel width, of the window's height (nx2arm-c3: the mock-up's wide panel; a narrower window makes the whole panel smaller, ov_menu_rect)
#define OV_MENU_PAD 0.03f
#define OV_C3_VAL_W 0.30f   // (c3menu7) Crysis 3's menu: the share of a row its value takes, at the right (the arrows at its ends)
int dm_ov_choices(int item);   // gfx_vk_present.c: how many values a row steps through, 0 for the others
#define OV_C3_RUN_MIN 100    // (c3corsa1) how far forward the finger goes before the run starts, percent of the stick's radius (the Run distance slider, settings.txt c3run=)
#define OV_C3_RUN_MAX 300   // (c3corsa2) the user: a scale, 1 / 1.5 / 2 / 2.5 / 3
#define OV_C3_SENS_MIN 1    // the finger's look, 50 its own speed (the Sensitivity and Aim sensitivity sliders, settings.txt c3look= / c3looka=)
#define OV_C3_SENS_MAX 100
static inline int ov_c3_sens_no(int item) { return item == OVM_C3_SENS ? 0 : item == OVM_C3_SENSA ? 1 : item == OVM_C3_SENSG ? 2 : item == OVM_C3_SENSGA ? 3 : -1; }   // which of the four a row is (front_android.c g_c3sens), -1 none
#define OV_OPACITY_MIN 20    // the gamepad's opacity, percent (the Opacity slider, settings.txt opacity=)
#define OV_OPACITY_MAX 80
// what the menu shows (-1 = closed): bit 0 the gamepad is on, bit 1 rumble is on, bit 2 docked, bit 3 the frame rate shown, bits 4..7 the highlighted row + 1
// (0 = none), bit 8 the open tab's first bit and bit 19 its second (the Counter and Style tabs), bits 9..12 the opacity as steps of 5 from OV_OPACITY_MIN,
// bits 13..15 the sharpness in 25 percent steps, bit 23 the super resolution is on, bits 20..22 the last export's outcome (OVX_*), bit 24 the open tab's third bit
// (with bits 8 and 19, five tabs), bits 25..27 the frame-generation flags below, bit 28 the face buttons by label, bit 29 Exit game armed (the bottom row's "Exit game?" prompt),
// bit 30 the change toggle for rows that have no bit of their own (the counter options, the stick area, the frame-rate limit, the GPU turbo: the panel reads
// their live values and the toggle draws it again); bit 31 is never set (a negative state reads as "no menu", which is how a closed one is named). Bit 16: the text entry's panel instead (its edit
// count below); bit 17: the layout editor (OVE_ST_* below); bit 18: the save picker (OVS_ST)
#define OVM_TAB_BIT2 24   // dm_menu_state's tab third bit (bits 8 and 19 are the first two): both fronts pack it and the presenter decodes it
#define OVM_FRAMEGEN_BIT 25
#define OVM_FG_AVAILABLE_BIT 26
#define OVM_FG_UNCAPPED_BIT 27
#define OVT_ST 0x10000   // the mode bits of dm_menu_state, one each: OVT_ST the text entry, OVE_ST the layout editor, OVS_ST the save picker (tests/test_menu_bits.py)
int dm_menu_state(void);
enum { OVX_IDLE, OVX_BUSY, OVX_DONE, OVX_NOSAVE, OVX_FAILED };   // Export save: the button; copying; the export's name; the game has not saved yet; failed
int dm_save_note(char *out, int cap);   // front_android.c: the outcome (OVX_*) and the last export's name, or why it failed
static inline float ov_menu_scale(void) { float s = dm_overlay_scale(), fit = 0.73f; return s < fit ? s : fit; }   // the layout editor's toolbar and prompt
static inline void ov_menu_rect(float W, float H, float r[4]) {   // x, y, width, height in window pixels
    // (c3menu9) the user: the menu was hard to read and to touch, then a little too large: fewer and taller rows in 80% of the height; the menu button stays free above it and closes it (ov_c3_pill_at)
    const float rows = OVM_VIEW_ROWS * OV_MENU_ROW + 2 * OV_MENU_PAD; float s = fminf(dm_overlay_scale(), 0.80f / rows);
    s = fminf(s, W * 0.96f / (OV_MENU_W * H));   // a narrow window (16:10, 4:3): all of it smaller, its letters with it, so names and values keep apart
    r[2] = OV_MENU_W * H * s; r[3] = rows * H * s; r[0] = (W - r[2]) / 2; r[1] = fmaxf((H - r[3]) / 2, fminf(0.105f * H, H - r[3]));
}
static inline void ov_menu_rowrect(const float p[4], float slot, float r[4]) {
    float u = p[3] / (OVM_VIEW_ROWS * OV_MENU_ROW + 2 * OV_MENU_PAD);
    r[0] = p[0] + OV_MENU_PAD * u; r[1] = p[1] + (OV_MENU_PAD + slot * OV_MENU_ROW) * u; r[2] = p[2] - 2 * OV_MENU_PAD * u; r[3] = OV_MENU_ROW * u;
}
static inline int ov_menu_row_at(float x, float y, float W, float H) {   // the row under (x, y): 0..OVM_VIEW_ROWS-1, -1 the panel elsewhere, -2 outside it
    float r[4]; ov_menu_rect(W, H, r);
    if (x < r[0] || x >= r[0] + r[2] || y < r[1] || y >= r[1] + r[3]) return -2;
    float q[4]; ov_menu_rowrect(r, 0, q); int i = (int)floorf((y - q[1]) / q[3]);
    return i >= 0 && i < OVM_VIEW_ROWS ? i : -1;
}
// Crysis 3's menu: each tab's rows in groups, half a row of space above each with its name (the user's wish: apart, and told what they are). The group a row begins, NULL inside one
static inline const char *ov_menu_group(int item) {
    switch (item) {
    case OVM_PAD: return "Controller";
    case OVM_EDIT: return "Touch keys";
    case OVM_C3_RUN: return "Pad sensitivity";
    case OVM_MOTION: return "Gyroscope";
    case OVM_RUMBLE: return "Vibration and touch";
    case OVM_EXPORT: return "Saves";
    case OVM_FPS: return "Performance";
    case OVM_MODE: return "Picture";
    case OVM_C3_ZL: return "Aim";
    case OVM_C3_AA: return "Suit and weapons";
    case OVM_C3_SKP: return "Silent kill";
    case OVM_C3_HSTYLE: return "On the screen";
    case OVM_C3_ACT: return "Keys and hints";
    default: return NULL;
    }
}
static inline float ov_menu_gap(int tab, int row) {   // how much space there is above a row, all together, in rows
    float g = 0; for (int r = 1; r <= row && r < OVM_ROWS - 1; r++) if (ov_menu_item(tab, r) >= 0 && ov_menu_group(ov_menu_item(tab, r))) g += 0.5f; return g;
}
static inline int ov_menu_body_count(int tab) {   // (the space counts)
    int n = 0; for (int row = 1; row < OVM_ROWS - 1; row++) n += ov_menu_item(tab, row) >= 0; return n + (int)ceilf(ov_menu_gap(tab, OVM_ROWS - 2));
}
static inline int ov_menu_scroll_limit(int tab) { int n = ov_menu_body_count(tab) - OVM_VISIBLE; return n > 0 ? n : 0; }
static inline int ov_menu_body_row(int tab, int index) {
    int n = 0; for (int row = 1; row < OVM_ROWS - 1; row++) if (ov_menu_item(tab, row) >= 0 && n++ == index) return row;
    return -1;
}
static inline int ov_menu_body_index(int tab, int row) {
    int n = 0; for (int r = 1; r < OVM_ROWS - 1; r++) if (ov_menu_item(tab, r) >= 0) { if (r == row) return n; n++; }
    return -1;
}
static inline float ov_menu_scroll_slot(int tab, float offset, int row) {
    return row == 0 ? 0 : row == OVM_ROWS - 1 ? OVM_VIEW_ROWS - 1 : 1 + ov_menu_body_index(tab, row) + ov_menu_gap(tab, row) - offset;
}
static inline int ov_menu_scroll_rowrect(const float p[4], int tab, float offset, int row, float r[4]) {
    if (ov_menu_item(tab, row) < 0) return 0;
    float slot = ov_menu_scroll_slot(tab, offset, row); ov_menu_rowrect(p, slot, r);
    return row == 0 || row == OVM_ROWS - 1 || (slot + 1 > 1 && slot < OVM_VIEW_ROWS - 1);
}
static inline int ov_menu_scroll_row_at(float x, float y, float W, float H, int tab, float offset) {
    float p[4], r[4]; ov_menu_rect(W, H, p);
    if (x < p[0] || x >= p[0] + p[2] || y < p[1] || y >= p[1] + p[3]) return -2;
    ov_menu_rowrect(p, 0, r); float slot = (y - r[1]) / r[3];
    if (slot < 0 || slot >= OVM_VIEW_ROWS) return -1;
    if (slot < 1) return 0;
    if (slot >= OVM_VIEW_ROWS - 1) return OVM_ROWS - 1;
    float v = slot - 1 + offset; int n = 0;
    for (int row = 1; row < OVM_ROWS - 1; row++) if (ov_menu_item(tab, row) >= 0) { float top = (float)n++ + ov_menu_gap(tab, row); if (v >= top && v < top + 1) return row; }
    return -1;   // the space between two groups
}
static inline float ov_menu_scroll_reveal(int tab, float offset, int row) {
    float n = ov_menu_gap(tab, row); for (int r = 1; r < OVM_ROWS - 1; r++) if (ov_menu_item(tab, r) >= 0) {
        if (r == row) { if (n < offset) offset = n; else if (n + 1 > offset + OVM_VISIBLE) offset = n - OVM_VISIBLE + 1; break; } n++;
    }
    int limit = ov_menu_scroll_limit(tab); return offset < 0 ? 0 : offset > limit ? limit : offset;
}
static inline int ov_menu_scroll_drag(int tab, int start, float delta_rows) {
    int value = start + (int)lroundf(delta_rows * OVM_SCROLL_UNITS), limit = ov_menu_scroll_limit(tab) * OVM_SCROLL_UNITS;
    return value < 0 ? 0 : value > limit ? limit : value;
}
static inline int ov_menu_tab_at(float x, const float p[4]) { float r[4]; ov_menu_rowrect(p, 0, r); int n = ovm_tabs(), t = (int)((x - r[0]) / (r[2] / n)); return t < 0 ? 0 : t >= n ? n - 1 : t; }
static inline int ov_menu_fg_choice(int item) { return item == OVM_FG_TARGET; }
static inline float ov_menu_fg_choice_width(const float row[4]) { return row[2] * 0.30f; }
static inline int ov_menu_fg_choice_at(float x, const float panel[4], float index) {
    float row[4]; ov_menu_rowrect(panel, index, row);
    float end = row[0] + row[2] - row[3] * 0.15f, width = ov_menu_fg_choice_width(row);
    if (x < end - 2 * width || x >= end) return -1;
    return x >= end - width;
}
// the Opacity slider's track in its row (x, y of its left end's centre line, width): the right part of the row, room for the value after it
static inline void ov_menu_track(const float p[4], float row, float t[3]) { float r[4]; ov_menu_rowrect(p, row, r); t[0] = r[0] + r[2] * 0.40f; t[1] = r[1] + r[3] / 2; t[2] = r[2] * 0.44f; }
static inline int ov_menu_track_value(float x, const float p[4], float row) {   // the opacity a finger at x sets, whole 5 percents
    float t[3]; ov_menu_track(p, row, t); float f = (x - t[0]) / t[2]; f = f < 0 ? 0 : f > 1 ? 1 : f;
    return OV_OPACITY_MIN + 5 * (int)lroundf(f * (OV_OPACITY_MAX - OV_OPACITY_MIN) / 5);
}
static inline int ov_menu_track_pct(float x, const float p[4], float row) {   // the same track as a percent of its width 0..100 (the Sharpness slider)
    float t[3]; ov_menu_track(p, row, t); float f = (x - t[0]) / t[2]; f = f < 0 ? 0 : f > 1 ? 1 : f;
    return (int)lroundf(f * 100.0f);
}

// ---- the layout editor (front_android.c, from the menu's Edit layout): the game stays held; every control (the menu button too) can be dragged, and
// resized by a pinch or the toolbar's - and + (the tapped control, or all of them when none is). A toolbar under the top edge: its hint line and buttons;
// Cancel with changes asks first, in a prompt in the middle. Both are drawn into the menu panel's raster (gfx_vk_present.c ov_edit_panel) ----
enum { OVE_SMALLER, OVE_BIGGER, OVE_RESET, OVE_CANCEL, OVE_SAVE, OVE_GRID, OVE_HIDE, OVE_WHEEL, OVE_CROSS, OVE_PREV, OVE_NEXT, OVE_UNDO, OVE_N, OVE_DISCARD = OVE_N, OVE_KEEP, OVE_ALL };   // OVE_HIDE: hide / show the chosen control
// the editor's state in dm_menu_state: bit 17, bit 0 the prompt is open, bit 1 something changed, bit 2 grid snapping, bit 3 the chosen control is hidden,
// bits 4..7 the button held + 1, bits 8..15 the chosen control + 1
#define OVE_ST 0x20000
#define OVE_GRID_ON 4
#define OVE_SEL_HIDDEN 8
#define OVE_SEL_WHEEL 0x100000   // (patch-c3wsel1) the chosen control is in the wheel
#define OVE_WHEEL_OK 0x200000   // (patch-c3wsel1) the chosen control can go in the wheel (a button, on the game's pad)
// (c3edpad1) the pad being edited (bits 22, 23: 0 the game's, 1 the menus', 2 the weapon menu's, 3 the suit menu's), a control being dragged (the toolbar is out of the way),
// something to undo, and the chosen control's size (bits 26..30: 5% steps from 50%)
#define OVE_PAD(st) (((st) >> 22 & 3) | ((st) >> 19 & 1) << 2)   // (c3auto: five pads, 4 the vehicle's)
#define OVE_DRAGGING 0x1000000
#define OVE_UNDO_OK 0x2000000
#define OVE_PCT(st) (50 + 5 * ((st) >> 26 & 31))
#define OVE_HEAD 0.30f   // the toolbar's first row, as a fraction of its height: the pad's name between two arrows (a swipe over it changes the pad too)
#define OVE_GRID_ROWS 20   // Snap to grid's rows; its cells are square
#define OVE_SCALE_MIN 0.5f   // a control's size factor
#define OVE_SCALE_MAX 2.0f
int dm_overlay_ed_low(void) __attribute__((weak));
int dm_c3_tab_on(void) __attribute__((weak));   // nx2arm-c3 (c3tab1): the top centre tab (CRYSIS 3 / the energy bar) stands for the gear in play
// (c3sottile1) the user: the tab was the heaviest thing on the screen. Drawn thin, as the game's own bar; a touch still counts in the old, tall place (ov_c3_tab_rect). DM_C3_TAB_THIN: 0 short, 1 long, 2 the middle one: as wide as the old tab, a little over half as tall (the thin ones were too thin)
#ifndef C3_TAB_THIN
#define C3_TAB_THIN 2
#endif
static inline int ov_c3_tab_thin(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_TAB_THIN"); v = e ? atoi(e) : C3_TAB_THIN; } return v; }
static inline void ov_c3_tab_look(float W, float H, float r[4]) { int t = ov_c3_tab_thin(); r[2] = H * (t == 2 ? 0.39f : t ? 0.4444f : 0.3056f); r[3] = H * (t == 2 ? 0.0454f : t ? 0.0278f : 0.0315f); r[0] = (W - r[2]) / 2; r[1] = 0; }
static inline void ov_c3_tab_rect(float W, float H, float r[4]) { r[2] = H * (ov_c3_tab_thin() == 1 ? 0.4444f : 0.39f); r[3] = H * 0.074f; r[0] = (W - r[2]) / 2; r[1] = 0; }   // nx2arm-c3 (c3edlow1): the chosen control sits under the toolbar's place, so the toolbar goes to the bottom
static inline float ov_ed_scale(void) {   // (c3edbig1) the user: bigger letters in the pad editor. The toolbar (and its words) DM_ED_SCALE times as large (default 1.25)
    static float k = 0; if (k <= 0) { const char *e = getenv("DM_ED_SCALE"); k = e && atof(e) >= 0.5 && atof(e) <= 2 ? (float)atof(e) : 1.25f; } return k;
}
static inline void ov_ed_rect_top(float W, float H, float r[4]) {   // the toolbar's own place: under the top edge, in the middle (below the menu button's place)
    float s = ov_menu_scale() * ov_ed_scale(); r[2] = fminf(0.85f * H * s, W * 0.96f); r[3] = fminf(0.29f * H * s, 0.40f * H); r[0] = (W - r[2]) / 2; r[1] = 0.13f * H;
}
static inline void ov_ed_rect(float W, float H, float r[4]) {   // the toolbar, in window pixels (at the bottom while the chosen control is under its own place)
    ov_ed_rect_top(W, H, r); if (dm_overlay_ed_low && dm_overlay_ed_low()) r[1] = H - r[3] - 0.06f * H;
}
static inline void ov_ed_prompt_rect(float W, float H, float r[4]) {   // the discard prompt, in the middle
    float s = ov_menu_scale(); r[2] = fminf(0.75f * H * s, W * 0.9f); r[3] = 0.30f * H * s; r[0] = (W - r[2]) / 2; r[1] = (H - r[3]) / 2;
}
static inline void ov_ed_button(int i, const float p[4], float b[4]) {   // button i in its panel p (the toolbar's, or the prompt's for OVE_DISCARD, OVE_KEEP)
    // (c3edcross1) the second row: Grid, Cross (Action cross on / off), Ruota, Hide
    // (c3edwheel2) the user: "Metti in ruota" is not needed (a key is dragged onto the wheel): no room for it, the row is Grid, Cross, Hide
    // (c3edpad1) three rows: the pad's name between its arrows; - and + with the chosen control's name and size between them, Hide, Undo; Grid, Cross, Reset, Cancel, Save
    static const float x0[OVE_ALL] = {0.15f, 5.10f, 4.35f, 6.40f, 8.10f, 0.15f, 6.40f, 0.f, 2.35f, 0.15f, 8.75f, 8.10f, 0.50f, 5.20f}, w[OVE_ALL] = {1.10f, 1.10f, 1.95f, 1.60f, 1.75f, 2.10f, 1.60f, 0.f, 1.90f, 1.10f, 1.10f, 1.75f, 4.30f, 4.30f};
    static const float y0[OVE_ALL] = {0.36f, 0.36f, 0.69f, 0.69f, 0.69f, 0.69f, 0.36f, 0.69f, 0.69f, 0.05f, 0.05f, 0.36f, 0.50f, 0.50f}, h[OVE_ALL] = {0.26f, 0.26f, 0.26f, 0.26f, 0.26f, 0.26f, 0.26f, 0.26f, 0.26f, 0.25f, 0.25f, 0.26f, 0.36f, 0.36f};
    float u = p[2] / 10; b[0] = p[0] + x0[i] * u; b[1] = p[1] + y0[i] * p[3]; b[2] = w[i] * u; b[3] = h[i] * p[3];
}
// (c3edpad2) a control the pad cannot do without: the editor does not hide it (hidden, there was no way out of the weapon menu, or no way to confirm). pad: OVE_PAD
static inline int ov_ed_keep(const ov_ctl *c, int pad) {
    if (c->kind == OV_MENU) return 1;
    if (pad == 0) return 0;
    if (c->kind == OV_DPAD) return pad != 2;
    if (c->kind != OV_BUTTON) return 0;
    if (pad == 4) return c->btn == DM_BTN_ZR || c->btn == DM_BTN_ZL || c->btn == DM_BTN_Y;   // (c3auto) go, brake, get out
    return pad == 2 ? c->btn == DM_C3_BTN_WEAPONMENU : c->btn == DM_BTN_A || c->btn == DM_BTN_B || (pad == 1 ? c->btn == DM_BTN_Y : c->btn == DM_BTN_MINUS);
}
static inline int ov_ed_button_at(float x, float y, const float p[4], int first, int n) {   // the button of first..first+n-1 under (x, y), -1 none
    for (int i = first; i < first + n; i++) { float b[4]; ov_ed_button(i, p, b); if (x >= b[0] && x < b[0] + b[2] && y >= b[1] && y < b[1] + b[3]) return i; }
    return -1;
}

// ---- the save picker (front_android.c, from the menu's Import save): the pause menu's panel and rows, with what front_android.c puts in each row: the saves in
// saves/ newest first, OVM_VIEW_ROWS - 2 to a page (left and right page), then the confirmation, then the note that the game closes. dm_menu_state: bit 18, bits 4..7
// the highlighted row + 1, bits 20..27 the picker's edit count (a page, a confirmation) ----
#define OVS_ST 0x40000
enum { OVS_EMPTY, OVS_TITLE, OVS_ITEM, OVS_NOTE, OVS_BUTTON, OVS_BACK };   // a row: nothing; the title (left) and the page (right); a save (its name, its size);
typedef struct { int style; char left[80], right[40]; } ov_srow;            // a line of text; a button (the import); Back or Cancel, centred as Resume is
int dm_save_rows(ov_srow rows[OVM_VIEW_ROWS]);   // front_android.c: the picker's rows, 0 when it is not open

// ---- the text entry's keyboard (front_android.c front_text_input, drawn by gfx_vk_present.c ov_text_panel), in the pause menu's panel rectangle ----
// Four rows of ten character keys and a row of four wide ones; p is the panel's rectangle (x, y, width, height: the window's for touches, the raster's for drawing).
// The panel: the title (its top 13%), the text field (to 28%), the keys (to 90%), the key hints
#define OVK_N 44
static const char *const OVK_ROWS[4] = {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm-._"};
enum { OVK_SHIFT = 40, OVK_SPACE, OVK_DEL, OVK_OK };
static inline void ov_kb_key(int i, const float p[4], float r[4]) {   // key i's rectangle, a small gap inside its cell
    float pad = p[2] * 0.03f, w = p[2] - 2 * pad, top = p[1] + p[3] * 0.30f, kh = p[3] * 0.60f / 5;
    if (i < 40) { float kw = w / 10; r[0] = p[0] + pad + (i % 10) * kw; r[1] = top + (i / 10) * kh; r[2] = kw; r[3] = kh; }
    else { static const float x0[4] = {0, 0.2f, 0.65f, 0.8f}, ww[4] = {0.2f, 0.45f, 0.15f, 0.2f}; r[0] = p[0] + pad + x0[i - 40] * w; r[1] = top + 4 * kh; r[2] = ww[i - 40] * w; r[3] = kh; }
    float g = kh * 0.06f; r[0] += g; r[1] += g; r[2] -= 2 * g; r[3] -= 2 * g;
}
static inline int ov_kb_at(float x, float y, const float p[4]) {   // the key under (x, y), -1 none
    for (int i = 0; i < OVK_N; i++) { float r[4]; ov_kb_key(i, p, r); if (x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3]) return i; }
    return -1;
}
static inline int ov_kb_char(int i, int shift) {   // a character key's character (0 for the wide keys)
    if (i < 0 || i >= 40) return 0;
    int c = OVK_ROWS[i / 10][i % 10]; return shift && c >= 'a' && c <= 'z' ? c - 32 : c;
}
static inline int ov_kb_move(int i, int dx, int dy) {   // the d-pad's move from key i (rows wrap; the wide row maps to the columns above it)
    if (i < 0) return 0;
    static const int wide_col[4] = {0, 4, 7, 9};   // the column each wide key sits under
    int col = i < 40 ? i % 10 : wide_col[i - 40], row = i < 40 ? i / 10 : 4;
    if (dy) { row = (row + dy + 5) % 5; if (row == 4) return col < 2 ? OVK_SHIFT : col < 6 ? OVK_SPACE : col < 8 ? OVK_DEL : OVK_OK; return row * 10 + col; }
    if (row == 4) return 40 + (i - 40 + dx + 4) % 4;
    return row * 10 + (col + dx + 10) % 10;
}

// patch-c3use1 (NxBridge, Crysis 3): the pop-up USA / PRENDI button (loader.c dm_c3_use_state), a circle as large as Y, DM_C3_USE_DX / DY Y-radii from
// Y's centre (it follows Y when Y is moved in the editor); o = centre x, y and radius in pixels; 0 without a Y button
void dm_c3_use_off(float *dx, float *dy); void dm_c3_grab_off(float *dx, float *dy);
// (patch-c3use6) which: 0 = USA / PRENDI beside Y, 1 = AFFERRA (R3) beside ZR; both as large as Y, their offsets in Y-radii
// (patch-c3sep2) the USA hand where the player put it: the usa control (the editor places and sizes it like a button; in play it is not drawn and not
// touched, only the pop-up shows there). Hidden in the editor: the hand next to Y as before
static inline const ov_ctl *ov_c3_use_ctl(const ov_ctl *L) {
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_C3_BTN_USE) return ov_off(&L[i]) ? NULL : &L[i];
    return NULL;
}
// (patch-c3sep2) the d-pad's arrows as buttons of their own (patch-c3sep1): only on the game's pad; the menus keep the d-pad
static inline int ov_c3_arrow(const ov_ctl *c) { return c->kind == OV_BUTTON && (c->btn & (DM_BTN_LEFT | DM_BTN_UP | DM_BTN_RIGHT | DM_BTN_DOWN)) != 0; }
int dm_c3_use_state(void);
// (c3sparolucch1) the user: the hacking's padlock on the fire key, large. No weapon is in hand while the visor is open, so that key is free then. The fire key's index, -1: it is not on the pad (the padlock by the hand's place then)
int dm_overlay_gone(int layout, int ctl) __attribute__((weak)); int dm_overlay_layout(void);
static inline int ov_c3_lock_ctl(const ov_ctl *L) {
    int l = dm_overlay_layout();
    if (dm_c3_use_state() != 3) return -1;
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_ZR) return ov_off(&L[i]) || dm_overlay_hidden(l, i) || (dm_overlay_gone && dm_overlay_gone(l, i)) ? -1 : i;
    return -1;
}
static inline int ov_c3_pop_box(const ov_ctl *L, float W, float H, int which, float o[3]) {
    { const ov_ctl *uc = ov_c3_use_ctl(L); float bu[4];   // (patch-c3sep2) the USA hand where the player put it
      if (uc) { ov_box(uc, W, H, bu); o[0] = bu[0]; o[1] = bu[1]; o[2] = fminf(bu[2], bu[3]);
          // (patch-c3grab3) AFFERRA (R3 special, Y on a person) there too, with the other pop-ups; with the USA hand up at the same time, just above it
          if (which && dm_c3_use_state()) { o[1] -= o[2] * 2.3f; if (o[1] < o[2]) o[1] += o[2] * 4.6f; }
          return 1; } }
    float r = 0, ax = 0, ay = 0, b[4], dx, dy; int ok = 0; uint64_t anchor = which ? DM_BTN_ZR : DM_BTN_Y;
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_Y) { ov_box(&L[i], W, H, b); r = fminf(b[2], b[3]); }
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == anchor) { ov_box(&L[i], W, H, b); ax = b[0]; ay = b[1]; ok = 1; }
    if (!ok || r <= 0) return 0;
    if (which) dm_c3_grab_off(&dx, &dy); else dm_c3_use_off(&dx, &dy);
    o[0] = ax + dx * r; o[1] = ay + dy * r; o[2] = r; return 1;
}
static inline int ov_c3_use_box(const ov_ctl *L, float W, float H, float o[3]) { return ov_c3_pop_box(L, W, H, 0, o); }

// patch-c3ctx1 (NxBridge, Crysis 3): the pads by context (loader.c dm_c3_ctx_mask: the buttons to show, ~0 = all); sticks hidden in a context's pad
uint32_t dm_c3_ctx_mask(void); uint32_t dm_c3_hint_asked(void);
int dm_c3_menu_hide(uint32_t btn) __attribute__((weak));   // loader.c
static inline int ov_c3_ctx_shows(const ov_ctl *c, uint32_t cm) {
    if (cm == ~0u) return 1;
    if (c->kind == OV_BUTTON && c->btn == DM_C3_BTN_USE) return 0;   // (c3edpad2) the USA hand pops up in play only: not a key of the menus' pads
    if ((c->kind == OV_BUTTON || c->kind == OV_DPAD) && dm_c3_menu_hide && dm_c3_menu_hide(c->kind == OV_DPAD ? 0xf000u : (uint32_t)c->btn)) return 0;   // (c3simboli1) the pause with the map: not the keys it does not name
    { static int plain = -1; if (plain < 0) { const char *pe = getenv("DM_C3_MENU_PLAIN"); plain = pe && atoi(pe) > 0; } if (plain) return 1; }   // (patch-c3plain2) the menus' pads show every control (their places: the factory's, or the player's own)
    if (ov_c3_arrow(c)) return 0;   // (patch-c3sep2) the arrows: the game's pad only
    if (c->kind == OV_BUTTON) return (c->btn & cm) != 0;
    if (c->kind == OV_DPAD) return (cm & (DM_BTN_LEFT | DM_BTN_UP | DM_BTN_RIGHT | DM_BTN_DOWN)) != 0;
    if (c->kind == OV_STICK_L) return (cm & DM_C3_SHOW_STICK_L) != 0;   // (patch-c3sep1) the weapon menu's pad has the left stick
    if (c->kind == OV_STICK_R) return 0;
    return 1;   // the menu button
}

// nx2arm-c3 (c3auto): the vehicle pad, a set of its own (front_android.c set 4, "auto"; loader.c says when): the keys it has, by the order of c3_car_icons.h; -1 not one of them
static inline int ov_c3_car(const ov_ctl *c) {
    if (c->kind != OV_BUTTON) return -1;
    switch (c->btn) { case DM_BTN_ZR: return 0; case DM_BTN_ZL: return 1; case DM_BTN_B: return 2; case DM_BTN_Y: return 3; case DM_BTN_A: return 4; case DM_BTN_LS: return 5; case DM_BTN_L: return 6; case DM_BTN_R: return 7; default: return -1; }
}
int dm_c3_car_pad(void);   // front_android.c: 1 while the vehicle pad is the one in use (or in the editor)

// patch-c3wheel1 (NxBridge, Crysis 3): the actions' wheel (overlay_default.tsv ruota, like Doom 2016's): held, its five actions come up in a circle; the finger's
// direction from where it went down picks one (a short vibration at each change of icon), letting go does it, letting go in the middle does nothing; a quick tap
// does the last one again. Clockwise from the top: Visore (Up tapped), Nanovisione (Up held), Granata tipo (Right), Menu armi (Minus kept held), Fuoco / munizioni
// (Left). Only on the game's pad (its bit is in no context's mask). front_android.c plays it, gfx_vk_present.c draws it; both place it here
#define OV_C3_ARR_R 0.135f     // (c3frecce2) the four arrows round the cross or the bow's key: how far from its middle, and how large, in parts of the height
#define OV_C3_ARR_D 0.090f
#define OV_C3_ARR_ROOM (OV_C3_ARR_R + 0.65f * OV_C3_ARR_D)
#define OV_C3_WHEEL_N 4   // (patch-c3swipe1: 4 directions, up right down left; was 6) (patch-c3wsel1) at most 6 icons: which and in what order the player chooses in the layout editor (front_android.c dm_c3_wheel_items)
static inline const ov_ctl *ov_c3_wheel_ctl(const ov_ctl *L) {   // the wheel's button, NULL when the layout has none or the player hid it
    for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_C3_BTN_WHEEL) return ov_off(&L[i]) ? NULL : &L[i];
    return NULL;
}
static inline float ov_c3_wheel_angle(int i, int n) { return -1.5707963f + (float)i * 6.2831853f / (float)(n > 0 ? n : 1); }   // item i of n: its direction (radians, y down): 0 at the top, clockwise
// (patch-c3wsel1) what can go in the wheel: any button of the pad but the wheel itself and the USA hand's place
static inline int ov_c3_wheel_can(const ov_ctl *c) { return c->kind == OV_BUTTON && c->btn != DM_C3_BTN_WHEEL && c->btn != DM_C3_BTN_USE; }
// where the open wheel is drawn, in pixels: g[0], g[1] its centre (the button's, moved in so the whole wheel stays on the screen), g[2] the radius its icons sit
// on, g[3] an icon's width. Sizes follow the gamepad's height; DM_C3_WHEEL_SIZE (default 1) scales them
static inline void ov_c3_wheel_geom(const ov_ctl *wc, float W, float H, float g[4]) {
    static float sz = -1; if (sz < 0) { const char *e = getenv("DM_C3_WHEEL_SIZE"); sz = e && atof(e) > 0.3 && atof(e) < 1.6 ? (float)atof(e) : 1.0f; }
    float b[4], y0 = 0, h = H, bh; ov_box(wc, W, H, b); if (ov_band(W, H, &y0, &bh)) h = bh;
    float R = 0.25f * h * sz, D = 0.15f * h * sz, Rb = fminf(R + 0.62f * D, h * 0.49f);
    g[0] = fminf(fmaxf(b[0], Rb), W - Rb); g[1] = fminf(fmaxf(b[1], y0 + Rb), y0 + h - Rb); g[2] = R; g[3] = D;
}
static inline float ov_c3_wheel_outer(const float g[4]) { return g[2] + 0.62f * g[3]; }   // the dark disc's radius
// (patch-c3wsel1) the old fixed five (DM_C3_WHEEL_ORDER, ov_c3_wheel_item) are gone: the wheel holds the controls the player put in it (settings.txt wheel=)

// patch-c3hub1 (NxBridge, Crysis 3): the gear (the menu button, at the top in the middle) in the game's pad: a tap opens a row of three icons under it, Menu
// Crysis (+ tapped), Menu tuta (− tapped: the suit's perks), nx2Arm (this app's menu); a tap on one does it, a tap elsewhere closes the row (and does what it
// does), as does the gear again or 6 s. + and − leave the game's pad (they are in the row). Elsewhere (menus, films, the gamepad hidden) the button opens nx2Arm's
// menu as before. DM_C3_HUB=0: as before everywhere. front_android.c plays it, gfx_vk_present.c draws it; both place it here
// nx2arm-c3: a back key of its own on the menus' pads (the game's B), at the left under the counter; front_android.c presses B, gfx_vk_present.c draws it
int dm_c3_back_pos(float *fx, float *fy) __attribute__((weak));   // front_android.c: where the player dragged it (fractions of the window), 0 = the default place
static inline void ov_c3_back_box(float W, float H, float o[3]) {
    float fx, fy; if (dm_c3_back_pos && dm_c3_back_pos(&fx, &fy)) { o[0] = fx * W; o[1] = fy * H; } else { o[0] = H * 0.13f; o[1] = H * 0.34f; }
    o[2] = H * 0.075f; }
#define OV_C3_HUB_N 3
static inline int ov_c3_hub_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_HUB"); v = !(e && !atoi(e)); } return v; }
static inline const ov_ctl *ov_c3_hub_ctl(const ov_ctl *L) { for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_MENU) return &L[i]; return NULL; }
// (c3pill1) the user: without the tab the gear was hard to find and to hit: a wide key with three lines in its place (DM_C3_PILL=0: the gear). o: its centre, half width, half height
static inline int ov_c3_pill_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_PILL"); v = !(e && !atoi(e)); } return v && ov_c3_hub_on(); }
static inline int ov_c3_pill_box(const ov_ctl *L, float W, float H, float o[4]) {
    const ov_ctl *m = ov_c3_pill_on() ? ov_c3_hub_ctl(L) : NULL; if (!m || ov_off(m)) return 0;
    float b[4], y0, bh, h = ov_band(W, H, &y0, &bh) ? bh : H; ov_box(m, W, H, b); o[0] = b[0]; o[1] = b[1]; o[2] = h * 0.0575f; o[3] = h * 0.0245f; return 1;   // (c3pill4) 15% more: beyond it the arcs' weapon and the count are touched
}
static inline int ov_c3_pill_at(const ov_ctl *L, float W, float H, float x, float y) {   // a touch on it, with a small margin (none under it: the menu's tabs are there)
    float o[4]; return ov_c3_pill_box(L, W, H, o) && fabsf(x - o[0]) < o[2] * 1.5f && y < o[1] + o[3];
}
// item i's centre and an icon's width, in pixels: in a row under the gear (above it when the gear is in the lower half), kept on the screen
// (patch-c3hub2) n icons in the row (the game's pad 3; the menus' pads fewer), i its place
static inline int ov_c3_hub_in_tab(void) { return dm_c3_tab_on && dm_c3_tab_on(); }   // (c3tabrow1) the tab stands for the gear: the row sits inside the tab
static inline void ov_c3_tab_rect_open(float W, float H, float r[4]) {   // (c3tabrow2) the tab while its row is open: wider and taller, it drops and grows from the top
    ov_c3_tab_rect(W, H, r); r[3] *= 2.2f; r[2] = H * 0.62f; r[0] = (W - r[2]) / 2; }
int dm_c3_pm(void) __attribute__((weak));   // (c3pm1) front_android.c: + and - always shown either side of the gear (DM_C3_PM=0 turns it off)
static inline int ov_c3_pm(void) { return !ov_c3_hub_in_tab() && dm_c3_pm && dm_c3_pm(); }
static inline void ov_c3_hub_item(const ov_ctl *m, float W, float H, int i, int n, float o[3]) {
    if (ov_c3_pm() && n > 0) {   // (c3pm1) + left of the gear and - right of it, on the gear's own line (only + where the pad has just that)
        float b[4]; ov_box(m, W, H, b); float half = fmaxf(b[2], b[3]), step = 2.3f * half;
        o[0] = b[0] + (i == 0 ? -step : step); o[1] = b[1]; o[2] = 0.9f * half; return; }
    if (ov_c3_hub_in_tab() && n > 0) {   // (c3tabrow1) n icons side by side inside the CRYSIS 3 tab, nothing drops below it
        float r[4]; ov_c3_tab_rect_open(W, H, r); float cw = r[2] / (float)n;
        o[0] = r[0] + cw * ((float)i + 0.5f); o[1] = r[1] + r[3] * 0.40f; o[2] = fminf(r[3] * 0.62f, cw * 0.55f); return; }   // (c3menutasti1) a key and its name under it
    float b[4], y0 = 0, h = H, bh; ov_box(m, W, H, b); if (ov_band(W, H, &y0, &bh)) h = bh;
    // nx2arm-c3: a half-moon round the gear, which stays in the middle: the icons on an arc under it (over it when the gear is low), 120 degrees for three
    float D = 0.13f * h, half = fmaxf(b[2], b[3]), R = 1.25f * half + 0.95f * D, down = b[1] < y0 + h / 2 ? 1.f : -1.f;
    // (c3hubrow1) the icons on one straight line, same height and same step (the half-moon's old x places), the middle one under the gear
    float step = n > 2 ? 0.866f * R : 1.4142f * R, cx = fminf(fmaxf(b[0], step * (float)(n - 1) / 2 + 0.6f * D), W - step * (float)(n - 1) / 2 - 0.6f * D);   // (whole on the screen)
    o[0] = cx + step * ((float)i - (float)(n - 1) / 2); o[1] = b[1] + down * R; o[2] = D;
}
static inline int ov_c3_hub_at(const ov_ctl *m, float W, float H, float x, float y, int n) {   // the place under (x, y), -1 none
    if (ov_c3_hub_in_tab() && n > 0) {   // (c3tabrow1) the tab split in n equal cells, a little room under it for the finger
        float r[4]; ov_c3_tab_rect_open(W, H, r); if (x < r[0] || x >= r[0] + r[2] || y < r[1] || y >= r[1] + r[3] + H * 0.02f) return -1;
        int c = (int)((x - r[0]) / (r[2] / (float)n)); return c < 0 ? 0 : c >= n ? n - 1 : c; }
    for (int i = 0; i < n; i++) { float o[3]; ov_c3_hub_item(m, W, H, i, n, o); if (hypotf(x - o[0], y - o[1]) < o[2] * 0.68f) return i; }
    return -1;
}
