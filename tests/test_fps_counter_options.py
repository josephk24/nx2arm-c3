"""The Android frame rate counter's options: the settings.txt keys, the profile rows and the counter's character set."""
from pathlib import Path
import unittest

from porter.upstream import android_profile


ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'


class FpsCounterOptions(unittest.TestCase):
    def test_driver_name_and_glyphs(self):
        core = (DM / 'android/gfx_vk_core.c').read_text(encoding='utf-8')
        present = (DM / 'android/gfx_vk_present.c').read_text(encoding='utf-8')
        # the version is decoded as the GPU log line does; every letter of the names the driver row can show is in the counter's character set
        self.assertIn('d >> 22, d >> 12 & 0x3ff, d & 0xfff', core)
        line = next(l for l in present.splitlines() if l.startswith('#define OV_FPS_CHARS'))
        chars = line.split('"')[1]
        for name in ('RENDER', 'DISPLAY', 'PRESENT', '渲染', '显示', '提交', 'TURNIP', 'QCOM', 'ARM', 'IMG', 'NVIDIA', 'AMD', 'INTEL', 'ID 0123456789ABCDEF.'):
            for ch in name:
                self.assertIn(ch, chars, f'{ch!r} of {name} is not a counter character')

    def test_profile_settings(self):
        for k, v in (('fps_rows', '31'), ('fps_pos', '3'), ('fps_colour', '4'), ('fps_outline', '0'), ('fps_size', '2')):
            self.assertIn(v, android_profile.SETTINGS[k])
        self.assertIn('16', android_profile.SETTINGS['fps_rows'])
        self.assertNotIn('32', android_profile.SETTINGS['fps_rows'])
        self.assertNotIn('4', android_profile.SETTINGS['fps_pos'])


if __name__ == '__main__':
    unittest.main()
