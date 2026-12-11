# The pause menu's Motion aiming row (OVM_MOTION) and the sensor thread both shells must start.
# v0.4.1-alpha03/04 shipped without the app's JNI adapter starting input_thread: no sensor was
# ever registered (dumpsys sensorservice: no connection from the app's uid) and motion aiming was
# dead (Tears of the Kingdom's bow). These checks pin the wiring so it cannot silently drop again.
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from porter.upstream import android_profile

REPO = Path(__file__).resolve().parent.parent
ANDROID = REPO / 'nxnative/dm/android'


class MotionSwitch(unittest.TestCase):
    def test_menu_row_wiring(self):
        front = (ANDROID / 'front_android.c').read_text(encoding='utf-8')
        self.assertIn('else if (item == OVM_MOTION) { motion_set(!atomic_load(&g_motion_on)); settings_save(); }', front,
                      'the Game tab row flips the gyroscope live and persists it')
        self.assertIn('sscanf(line, "motion=%d", &v)', front, 'settings.txt motion= is read back (it shadows env from the first press)')
        self.assertRegex(front, r'fprintf\(f, "overlay=%d\\n.*motion=%d\\n"', 'settings_save writes motion=')
        self.assertIn('static void motion_set(int on)', front)
        present = (ANDROID / 'gfx_vk_present.c').read_text(encoding='utf-8')
        self.assertIn('case OVM_MOTION: return TR("Motion aiming", "体感瞄准");', present, 'the row has a label in both languages')
        self.assertIn('it == OVM_MOTION ? ov_motion_cur()', present, 'the switch draws the live value (DM_MOTION), as the GPU turbo row does')

    def test_input_thread_started_by_both_shells(self):
        header = (ANDROID / 'front_input.h').read_text(encoding='utf-8')
        self.assertIn('void dm_front_input_start(void);', header, 'the shell contract declares the input/sensor thread start')
        front = (ANDROID / 'front_android.c').read_text(encoding='utf-8')
        self.assertIn('void dm_front_input_start(void) {', front)
        self.assertRegex(front, r'dm_haptics_android_start\(act->vm[^;]+; dm_lan_android_start\(act->vm[^;]+;\n    dm_front_input_start\(\);',
                         'the NativeActivity shell starts it at boot')
        jni = (ANDROID / 'jni_android.c').read_text(encoding='utf-8')
        self.assertRegex(jni, r'dm_lan_android_start\(vm, E, ctx\); dm_front_input_start\(\);',
                         'the app shell starts it at boot — without it no sensor is ever registered')

    def test_menu_row_compiles_into_the_android_table_only(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the menu table check')
        harness = r'''
#include <assert.h>
#include "overlay_layout.h"
int main(void) {
#ifdef DM_LINUX
    for (int t = 0; t < OVM_TABS; t++) for (int i = 0; i < OVM_PER_TAB; i++) assert(OVM_TAB_ITEMS[t][i] != OVM_MOTION);   // the Linux front has no sensors
#else
    int found = 0;
    for (int i = 0; i < OVM_PER_TAB; i++) if (OVM_TAB_ITEMS[1][i] == OVM_MOTION) found = 1;   // the Game tab
    assert(found);
    assert(OVM_MOTION < OVM_N);
#endif
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_motion_') as tmp:
            tmp = Path(tmp)
            (tmp / 'android_profile.h').write_text(android_profile.header(None), encoding='utf-8')
            c, exe = tmp / 'check.c', tmp / 'check'
            c.write_text(harness, encoding='utf-8')
            for defs in ([], ['-DDM_LINUX']):
                result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', *defs, f'-I{tmp}',
                                         f'-I{ANDROID}', f'-I{REPO / "nxnative/dm/host"}', str(c), '-o', str(exe)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                result = subprocess.run([str(exe)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
