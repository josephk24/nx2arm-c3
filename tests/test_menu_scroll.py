"""Run the pause menu's real hit testing, gestures and controller navigation."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from porter.upstream import android_profile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc
from cc_cache import compile_cached

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'


class MenuScroll(unittest.TestCase):
    def test_production_raster_keeps_the_designed_label_size(self):
        cc = shutil.which('cc')
        if not cc:
            self.skipTest('a C compiler is required')
        source = (DM / 'android/gfx_vk_present.c').read_text(encoding='utf-8')
        draw = csrc.between(source, 'typedef struct { uint8_t *px; uint32_t stride', 'static void ov_menu_icon(')
        menu = csrc.between(source, 'static const uint8_t C_BG', "// The layout editor's toolbar")
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "overlay_layout.h"
#include "pixel_font.h"
static uint8_t *font;
static int chinese;
int dm_ui_zh(void) { return chinese; }
int dm_fps_opts(void) { return FPSO_DEFAULT; }
const uint8_t *dm_overlay_font(void) { return font; }
float dm_overlay_scale(void) { return 1; }
int dm_overlay_custom(int l,int c,float*x,float*y,float*s) {(void)l;(void)c;(void)x;(void)y;*s=1;return 0;}
int dm_menu_audio_available(void) { return 0; }
int dm_menu_exit_armed(void) { return 0; }
int dm_menu_lossless_import_available(void) { return 1; }
int dm_overlay_stretch(void) { return 0; }   // (the Fill screen row's live value)
int dm_overlay_stick_zone(void) { return 0; }   // (the Stick area row's segments)
int dm_save_note(char *s,int n) { if(n)s[0]=0;return OVX_IDLE; }
''' + draw + menu + r'''
int main(int argc,char **argv) {
    (void)C_HOT;
    assert(argc==2); FILE *f=fopen(argv[1],"rb");assert(f);
    fseek(f,0,SEEK_END);long size=ftell(f);rewind(f);font=malloc(size);assert(font);
    assert(fread(font,1,size,f)==(size_t)size);fclose(f);
    const float screens[][2]={{915,412},{1216,760},{1920,1080},{3168,1440}};
    for(chinese=0;chinese<=1;chinese++) for(unsigned k=0;k<sizeof screens/sizeof *screens;k++) {
        float p[4];ov_menu_rect(screens[k][0],screens[k][1],p);
        unsigned w=(unsigned)(p[2]/2)+1,h=(unsigned)(p[3]/2)+1;
        uint8_t *pixels=calloc((size_t)w*h,4);assert(pixels);
        int state=(1<<8)|(((60-OV_OPACITY_MIN)/5)<<9)|(3<<13);
        ov_canvas cv={pixels,w,0,0,w,h};ov_menu_panel(&cv,state,0);
        float r[4];ov_menu_rowrect((float[4]){0,0,w,h},1,r);
        // Compare the actual body label to a reference drawn at the intended scale in this language.
        uint8_t *expected=calloc((size_t)w*h,4);assert(expected);
        ov_canvas reference={expected,w,0,0,w,h};
        int scale=(int)fmaxf(1,roundf(r[3]*.30f/PF_CAP));
        cv_text(&reference,r[0]+r[3]*.15f,r[1]+r[3]/2,chinese?"显示帧率":"Show FPS",scale,C_DIM);
        unsigned ink=0;
        for(unsigned y=(unsigned)r[1];y<r[1]+r[3];y++) for(unsigned x=(unsigned)r[0];x<r[0]+r[2]*.36f;x++) {
            size_t i=4*((size_t)y*w+x);
            int actual=memcmp(pixels+i,C_DIM,4)==0, want=expected[i+3]!=0;
            assert(actual==want); ink+=want;
        }
        assert(ink>0);free(expected);
        state=(1<<19)|(((60-OV_OPACITY_MIN)/5)<<9)|(3<<13);   // Picture tab: the Sharpness slider is row 3 there
        memset(pixels,0,(size_t)w*h*4); ov_menu_panel(&cv,state,0);
        uint8_t *fixed=malloc((size_t)w*h*4);assert(fixed);memcpy(fixed,pixels,(size_t)w*h*4);
        float first[4],last[4];ov_menu_rowrect((float[4]){0,0,w,h},1,first);ov_menu_rowrect((float[4]){0,0,w,h},OVM_VIEW_ROWS-1,last);
        unsigned top=(unsigned)ceilf(first[1]),bottom=(unsigned)floorf(last[1]);
        for(int position=0;position<=ov_menu_scroll_limit(2)*OVM_SCROLL_UNITS;position+=137) {
            memset(pixels,0,(size_t)w*h*4);ov_menu_panel(&cv,state,position);
            float slot=ov_menu_scroll_slot(2,ov_menu_scroll_rows(position),3);
            if (slot >= 1 && slot <= OVM_VISIBLE) {
                float track[3]; ov_menu_track((float[4]){0,0,w,h},slot,track);
                size_t knob=(size_t)(track[1])*w+(unsigned)(track[0]+.75f*track[2]);
                assert(memcmp(pixels+4*knob,C_WHITE,4)==0); // Sharpness at 75%, on the shifted row
            }
            assert(ov_menu_raster_key(state,position)!=ov_menu_raster_key(state,position-1));
            assert(memcmp(fixed,pixels,(size_t)top*w*4)==0); // partial rows and scrollbar never cover the tabs
            assert(memcmp(fixed+(size_t)bottom*w*4,pixels+(size_t)bottom*w*4,(size_t)(h-bottom)*w*4)==0); // Resume stays fixed
        }
        free(fixed);free(pixels);
    }
    free(font);return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_menu_font_') as tmp:
            tmp = Path(tmp)
            (tmp/'android_profile.h').write_text(android_profile.header(None))
            src, exe = tmp/'raster.c', tmp/'raster'
            src.write_text(code, encoding='utf-8')
            build = compile_cached(cc, ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I'+str(tmp), '-I'+str(DM/'android'), '-I'+str(DM/'host')], src, exe, post=('-lm',))
            self.assertEqual(build.returncode, 0, build.stderr)
            font = DM/'third_party/fusion-pixel-font/fusion-pixel-12px-proportional-zh_tw.nxpf'
            result = subprocess.run([str(exe), str(font)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_swipes_do_not_activate_rows_and_controller_reveals_selection(self):
        cc = shutil.which('cc')
        if not cc:
            self.skipTest('a C compiler is required')
        front = (DM / 'android/front_android.c').read_text(encoding='utf-8')
        state = csrc.between(front, 'static _Atomic int g_menu_hi', 'static _Atomic int g_tx_ver')   # carries dm_menu_exit_armed with it
        code = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include "overlay_layout.h"
float dm_overlay_scale(void) { return 1; }
int dm_overlay_layout(void) { return 0; }
int dm_overlay_custom(int l, int c, float *x, float *y, float *s) { (void)l; (void)c; (void)x; (void)y; *s=1; return 0; }
int dm_menu_audio_available(void) { return 0; }
int dm_menu_lossless_import_available(void) { return 1; }
int dm_overlay_stretch(void) { return 0; }   // (the Fill screen row's live value)
enum { AMOTION_EVENT_ACTION_DOWN, AMOTION_EVENT_ACTION_UP, AMOTION_EVENT_ACTION_MOVE,
       AMOTION_EVENT_ACTION_CANCEL, AMOTION_EVENT_ACTION_POINTER_DOWN, AMOTION_EVENT_ACTION_POINTER_UP };
#define AMOTION_EVENT_ACTION_MASK 255
#define AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT 8
typedef struct { int32_t id; float x, y; } dm_front_pointer;   // front_input.h's pointer (jni.h is not on the host include path)
static _Atomic int g_edit, g_set_sharp, g_sp_on, g_set_opacity = 60, g_set_fg_target = 60;
static int actions, last_action = -1;
static void dm_overlay_redraw(void) {}
static void dm_haptics_android_tap(void) {}
static void settings_save(void) {}
static int ctl_at(float x,float y,float W,float H) { (void)x;(void)y;(void)W;(void)H;return -1; }
static void menu_do(int item) { actions++; last_action=item; }
static void menu_close(void) {}
static void ed_key(uint64_t bit) { (void)bit; }
static void sp_key(uint64_t bit) { (void)bit; }
''' + state + csrc.between(front, 'struct dm_front_input {', '};') + '};\n' + csrc.function(front, 'static void menu_sharp(') + csrc.function(front, 'static void menu_opacity(') + next(line for line in front.splitlines(True) if line.startswith('static void menu_tab(int t)')) + csrc.function(front, 'static void menu_set_fg_choice(') + csrc.function(front, 'static void menu_touch(') + csrc.function(front, 'static void menu_key(') + r'''
static struct dm_front_input fin;
static void touch(int action, float x, float y, float W, float H) {
    fin.action = action; fin.action_pointer = 0; fin.pointers = 1;
    fin.p[0].id = 0; fin.p[0].x = x; fin.p[0].y = y;
    menu_touch(&fin, W, H);
}
int main(void) {
    const float screens[][2]={{915,412},{1216,760},{3168,1440},{1080,2400}};
    for (unsigned n=0;n<sizeof screens/sizeof *screens;n++) {
        float W=screens[n][0], H=screens[n][1], p[4], r[4]; ov_menu_rect(W,H,p);
        assert(p[0]>=0 && p[1]>=0 && p[2]<=W && p[3]<=H);
        atomic_store(&g_menu_tab,1); atomic_store(&g_menu_scroll,0); g_menu_ptr=-1; actions=0;
        assert(ov_menu_body_count(1)==7 && ov_menu_scroll_limit(1)==2);   // Game: mode, frame-rate pin, GPU turbo, Motion aiming and saves (7 rows, 2 to scroll)
        assert(ov_menu_body_count(0)==6 && ov_menu_scroll_limit(0)==1);   // Gamepad: Stick area makes six without the audio action (issue #589)
        for (int offset=0;offset<=ov_menu_scroll_limit(1);offset++) for (int slot=0;slot<OVM_VIEW_ROWS;slot++) {
            ov_menu_rowrect(p,slot,r);
            int row=slot==0?0:slot==OVM_VIEW_ROWS-1?OVM_ROWS-1:ov_menu_body_row(1,offset+slot-1);
            assert(ov_menu_scroll_row_at(r[0]+r[2]/2,r[1]+r[3]/2,W,H,1,offset)==row);
            assert(ov_menu_scroll_slot(1,offset,row)==slot);
            assert(ov_menu_item(1,row)>=0);  // the unavailable audio action consumes no space
        }
        ov_menu_rowrect(p,5,r); float x=r[0]+r[2]*.2f, y=r[1]+r[3]/2, rh=r[3];
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H);
        int previous=0;
        for(int step=0;step<3;step++) {
            touch(AMOTION_EVENT_ACTION_MOVE,x,y-(.28f+step*.1f)*rh,W,H);
            int position=atomic_load(&g_menu_scroll);
            assert(position>previous && position<OVM_SCROLL_UNITS/2); // continuous movement below a single row
            previous=position;
        }
        touch(AMOTION_EVENT_ACTION_UP,x,y-.48f*rh,W,H);
        assert(atomic_load(&g_menu_scroll)==previous && actions==0); // release does not snap
        float fraction=ov_menu_scroll_rows(previous);
        assert(ov_menu_scroll_rowrect(p,1,fraction,5,r));
        x=r[0]+r[2]*.2f;y=r[1]+r[3]/2;
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H);touch(AMOTION_EVENT_ACTION_UP,x,y,W,H);
        assert(last_action==OVM_MOTION && actions==1); // hit test follows a fractionally shifted row (the Game tab's fifth body row)
        atomic_store(&g_menu_scroll,0);actions=0;
        ov_menu_rowrect(p,5,r);x=r[0]+r[2]*.2f;y=r[1]+r[3]/2;
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H);
        touch(AMOTION_EVENT_ACTION_MOVE,x,y-2.3f*rh,W,H);
        touch(AMOTION_EVENT_ACTION_UP,x,y-2.3f*rh,W,H);
        assert(atomic_load(&g_menu_scroll)==2*OVM_SCROLL_UNITS && actions==0); // no accidental row activation on swipe (the Game tab scrolls two rows now)
        atomic_store(&g_menu_tab,2); atomic_store(&g_menu_scroll,0);   // Picture tab: the frame-generation rows live here now
        int goal_row = ov_menu_body_row(2, 4);
        assert(ov_menu_item(2,goal_row)==OVM_FG_TARGET && ov_menu_scroll_rowrect(p,2,0,goal_row,r));
        x=r[0]+r[2]-r[3]*.15f-ov_menu_fg_choice_width(r)*.5f; y=r[1]+r[3]/2;
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H); touch(AMOTION_EVENT_ACTION_UP,x,y,W,H);
        assert(atomic_load(&g_set_fg_target)==0 && actions==0);
        atomic_store(&g_menu_hi,goal_row); menu_key(DM_BTN_LEFT);
        assert(atomic_load(&g_set_fg_target)==60);
        atomic_store(&g_menu_scroll,OVM_SCROLL_UNITS);   // FG_IMPORT is the 6th body row: one row of scroll reveals it
        assert(ov_menu_scroll_rowrect(p,2,1,6,r)); x=r[0]+r[2]*.8f; y=r[1]+r[3]/2;
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H); touch(AMOTION_EVENT_ACTION_UP,x,y,W,H);
        assert(last_action==OVM_FG_IMPORT && actions==1);
        ov_menu_rowrect(p,5,r); x=r[0]+r[2]*.2f; y=r[1]+r[3]/2;
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H);
        touch(AMOTION_EVENT_ACTION_MOVE,x,y+20*rh,W,H);
        touch(AMOTION_EVENT_ACTION_UP,x,y+20*rh,W,H);
        assert(atomic_load(&g_menu_scroll)==0 && actions==1); // clamps and does not close outside
        atomic_store(&g_menu_hi,-1);
        for (int i=0;i<OVM_ROWS*2;i++) {
            menu_key(DM_BTN_DOWN);
            int hi=atomic_load(&g_menu_hi);float offset=ov_menu_scroll_rows(atomic_load(&g_menu_scroll));
            assert(ov_menu_item(2,hi)>=0 && ov_menu_scroll_rowrect(p,2,offset,hi,r));
            if(hi>0 && hi<OVM_ROWS-1) {float slot=ov_menu_scroll_slot(2,offset,hi);assert(slot>=1 && slot+1<=OVM_VIEW_ROWS-1);}
        }
        atomic_store(&g_menu_scroll,OVM_SCROLL_UNITS); atomic_store(&g_menu_hi,6); menu_key(DM_BTN_A);
        assert(last_action==OVM_FG_IMPORT);
        menu_tab(0); assert(atomic_load(&g_menu_scroll)==0);
        ov_menu_rowrect(p,2,r); float track[3]; ov_menu_track(p,2,track);
        x=track[0]; y=track[1];
        touch(AMOTION_EVENT_ACTION_DOWN,x,y,W,H);
        touch(AMOTION_EVENT_ACTION_MOVE,x+track[2],y-rh,W,H);
        touch(AMOTION_EVENT_ACTION_UP,x+track[2],y-rh,W,H);
        assert(atomic_load(&g_set_opacity)==80 && atomic_load(&g_menu_scroll)==0);
        assert(ov_menu_scroll_slot(1,0,0)==0 && ov_menu_scroll_slot(1,2,0)==0);
        assert(ov_menu_scroll_slot(1,0,OVM_ROWS-1)==OVM_VIEW_ROWS-1);
        assert(ov_menu_scroll_slot(1,2,OVM_ROWS-1)==OVM_VIEW_ROWS-1);
        if (p[0] > 0) {   // the bottom row's split, on a screen where the panel's x offset is not 0 (the #463 case): Exit game on the left half, Resume on the right
            atomic_store(&g_menu_tab,0); atomic_store(&g_menu_scroll,0); g_menu_ptr=-1; actions=0;
            float rr[4]; ov_menu_scroll_rowrect(p,0,0,OVM_ROWS-1,rr); float ry=rr[1]+rr[3]/2;
            touch(AMOTION_EVENT_ACTION_DOWN,rr[0]+rr[2]*.25f,ry,W,H); touch(AMOTION_EVENT_ACTION_UP,rr[0]+rr[2]*.25f,ry,W,H);
            assert(last_action==OVM_EXIT && actions==1);   // the left half is Exit game
            touch(AMOTION_EVENT_ACTION_DOWN,rr[0]+rr[2]*.75f,ry,W,H); touch(AMOTION_EVENT_ACTION_UP,rr[0]+rr[2]*.75f,ry,W,H);
            assert(last_action==OVM_RESUME && actions==2);   // the right half is Resume
            atomic_store(&g_menu_exit_armed,1); menu_key(DM_BTN_DOWN);   // a controller key after arming disarms (up/down/L/R never reach menu_do)
            assert(atomic_load(&g_menu_exit_armed)==0);
            atomic_store(&g_menu_exit_armed,1);   // a touch on a tab after arming disarms too
            ov_menu_rowrect(p,0,r); touch(AMOTION_EVENT_ACTION_DOWN,r[0]+r[2]/2,r[1]+r[3]/2,W,H); touch(AMOTION_EVENT_ACTION_UP,r[0]+r[2]/2,r[1]+r[3]/2,W,H);
            assert(atomic_load(&g_menu_exit_armed)==0);
        }
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_menu_scroll_') as tmp:
            tmp = Path(tmp)
            (tmp / 'android_profile.h').write_text(android_profile.header(None))
            src, exe = tmp / 'check.c', tmp / 'check'
            src.write_text(code, encoding='utf-8')
            build = compile_cached(cc, ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I'+str(tmp), '-I'+str(DM/'android'), '-I'+str(DM/'host')], src, exe, post=('-lm',))
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
