"""The Build page's host requirements: only what the package does not carry.

`launcher/hostdeps.py` is plain Python (no Qt), so these run without a window; the
Build tab's rendering is `tests/test_launcher_deps_ui.py`.
"""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO))

from launcher import hostdeps   # noqa: E402


class TheRows(unittest.TestCase):
    """The rows a package's Build tab shows: its own pieces are not listed."""

    def setUp(self):
        # The machine's answers are patched: the tests never depend on what this
        # machine happens to have installed.
        patches = [
            mock.patch.object(hostdeps, 'bundled', return_value=True),
            mock.patch.object(hostdeps, '_compiler', return_value='/usr/bin/clang'),
            mock.patch.object(hostdeps, '_glslc', return_value='/usr/bin/glslc'),
            mock.patch.object(hostdeps, '_sdl_headers', return_value='/usr/include/SDL3'),
            mock.patch.object(hostdeps, '_library',
                              side_effect=lambda name, soname: {'SDL3': 'libSDL3.so.0',
                                                                'vulkan': 'libvulkan.so.1'}.get(name, '')),
            mock.patch.object(hostdeps, '_ffmpeg', return_value='pkg-config'),
            mock.patch.object(hostdeps, '_render_nodes', return_value=['renderD128']),
            mock.patch.object(hostdeps, '_disk', return_value=(100.0, '/home/player')),
        ]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)

    def keys(self):
        return [row.key for row in hostdeps.rows()]

    def test_a_package_does_not_list_its_own_pieces(self):
        """clang and glslc travel inside the package: a row about them would only say
        what the package already has."""
        self.assertNotIn('cc', self.keys())
        self.assertNotIn('glslc', self.keys())
        self.assertEqual(self.keys(), ['sdl3_headers', 'sdl3_runtime', 'ffmpeg',
                                       'vulkan', 'disk'])

    def test_a_checkout_asks_for_the_compiler_and_glslc(self):
        with mock.patch.object(hostdeps, 'bundled', return_value=False):
            self.assertIn('cc', self.keys())
            self.assertIn('glslc', self.keys())

    def test_a_missing_sdl_dev_install_line_covers_the_runtime_too(self):
        """libsdl3-dev pulls libsdl3-0: the line names it once, not twice."""
        with mock.patch.object(hostdeps, '_sdl_headers', return_value=''), \
                mock.patch.object(hostdeps, '_library',
                                  side_effect=lambda name, soname: '' if name == 'SDL3' else 'libvulkan.so.1'):
            self.assertEqual(hostdeps.install_command(),
                             'sudo apt-get install -y libsdl3-dev')

    def test_a_missing_runtime_alone_installs_the_runtime_package(self):
        with mock.patch.object(hostdeps, '_library',
                               side_effect=lambda name, soname: '' if name == 'SDL3' else 'libvulkan.so.1'):
            self.assertEqual(hostdeps.install_command(),
                             'sudo apt-get install -y libsdl3-0')

    def test_ffmpeg_is_optional_and_named_in_the_line(self):
        with mock.patch.object(hostdeps, '_ffmpeg', return_value=''):
            row = next(r for r in hostdeps.rows() if r.key == 'ffmpeg')
            self.assertFalse(row.ok)
            self.assertFalse(row.required)
            self.assertEqual(hostdeps.install_command(),
                             'sudo apt-get install -y libavcodec-dev libavutil-dev '
                             'libswscale-dev pkg-config')

    def test_vulkan_needs_the_loader_and_a_render_node(self):
        with mock.patch.object(hostdeps, '_library',
                               side_effect=lambda name, soname: '' if name == 'vulkan' else 'libSDL3.so.0'):
            row = next(r for r in hostdeps.rows() if r.key == 'vulkan')
            self.assertFalse(row.ok)
            self.assertTrue(row.required)
            self.assertEqual(row.packages, ('libvulkan1',))
        with mock.patch.object(hostdeps, '_render_nodes', return_value=[]):
            row = next(r for r in hostdeps.rows() if r.key == 'vulkan')
            self.assertFalse(row.ok)
            self.assertEqual(row.packages, (), 'a driver has no one package name')
            self.assertIn('/dev/dri', row.note)

    def test_nothing_missing_gives_no_command(self):
        self.assertTrue(all(row.ok for row in hostdeps.rows()))
        self.assertEqual(hostdeps.install_command(), '')


class TheBundle(unittest.TestCase):
    """`bundled()` reads the package's own signal: NX2A_TOOLCHAIN."""

    def test_a_toolchain_folder_is_a_bundle(self):
        with tempfile.TemporaryDirectory() as folder:
            clang = Path(folder) / 'clang/bin/clang'
            clang.parent.mkdir(parents=True)
            clang.write_bytes(b'not a real clang')
            with mock.patch.dict('os.environ', {'NX2A_TOOLCHAIN': folder}):
                self.assertTrue(hostdeps.bundled())
                self.assertNotIn('cc', [row.key for row in hostdeps.rows()])

    def test_no_toolchain_is_a_checkout(self):
        with mock.patch.dict('os.environ', {'NX2A_TOOLCHAIN': ''}):
            self.assertFalse(hostdeps.bundled())


if __name__ == '__main__':
    unittest.main()
