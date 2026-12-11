# The ARM Linux null host links no gfx_vk*.c: the overlay defaults it needs must stay in the Linux stand-in file.
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DM = REPO / 'nxnative/dm'
STANDIN = DM / 'linux/overlay_null.c'
BUILD = DM / 'android/build.py'
VK_PRESENT = DM / 'android/gfx_vk_present.c'
STANDINS = (
    'dm_overlay_scale',
    'dm_overlay_layout',
    'dm_overlay_off',
    'dm_external_active',
    'dm_overlay_dpi',
    'dm_overlay_custom',
    'dm_menu_audio_available',
    'dm_menu_lossless_import_available',
)


def missing_standins(text):
    return [name for name in STANDINS if not re.search(rf'^(?:float|int)\s+{name}\s*\(', text, re.M)]


class LinuxOverlayStandin(unittest.TestCase):
    def test_the_null_host_overlay_hooks_have_linux_standins(self):
        self.assertTrue(STANDIN.is_file(), f'{STANDIN.relative_to(REPO)} is missing')
        self.assertEqual(missing_standins(STANDIN.read_text(encoding='utf-8')), [])

    def test_the_checker_fails_when_any_standin_is_deleted(self):
        text = STANDIN.read_text(encoding='utf-8')
        for name in STANDINS:
            broken = re.sub(rf'^(?:float|int)\s+{name}\s*\([^\n]*\n', '', text, count=1, flags=re.M)
            self.assertEqual(missing_standins(broken), [name])

    def test_linux_builds_take_the_standin_through_the_linux_glob(self):
        build = BUILD.read_text(encoding='utf-8')
        self.assertRegex(build, r"out\s*=\s*list\(srcs\('linux/\*\.c'\)\)")
        self.assertRegex(build, r"if a\.gfx == 'null':\s*out\.append\(DM / 'android/gfx_null\.c'\)")

    def test_the_vulkan_defaults_are_still_weak(self):
        present = VK_PRESENT.read_text(encoding='utf-8')
        for name in STANDINS:
            self.assertRegex(present, rf'__attribute__\(\(weak\)\)[^\n]*\b{name}\s*\(')


if __name__ == '__main__':
    unittest.main()
